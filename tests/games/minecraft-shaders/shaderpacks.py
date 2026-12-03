#!/usr/bin/env python3
"""Runs Minecraft: Java Edition shader packs on WineMetalGL without anyone at
the keyboard: the game starts straight into a world with one pack enabled,
the glue saves frames, and the logs say whether the pack loaded (README.md).

  shaderpacks.py --work DIR setup [--world NAME]
  shaderpacks.py --work DIR fetch [SLUG ...]
  shaderpacks.py --work DIR run PACK|none [--tag T] [--seconds N] [--env K=V ...]
  shaderpacks.py --work DIR report TAG
  shaderpacks.py --work DIR sheet OUT.png RUN ...

DIR holds everything the runs write (game folder, packs, frames, caches):
nothing is written into the Minecraft folder or the repository.
"""
import argparse
import glob
import json
import os
import re
import shutil
import signal
import struct
import subprocess
import sys
import time
import urllib.request
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
MINECRAFT = os.path.expanduser('~/Library/Application Support/minecraft')
GLUE = os.path.expanduser('~/.local/share/winemetalgl/minecraft')
AGENT = 'winemetalgl-shader-pack-tests'


def version_json(version):
    return json.load(open(f'{MINECRAFT}/versions/{version}/{version}.json'))


def library_path(name):
    parts = name.split(':')
    group, artifact, version = parts[0], parts[1], parts[2]
    classifier = '-' + parts[3] if len(parts) > 3 else ''
    return f"{MINECRAFT}/libraries/{group.replace('.', '/')}/{artifact}/{version}/{artifact}-{version}{classifier}.jar"


def library_applies(library):
    name = library['name']
    if 'natives-' in name and not name.endswith('natives-macos-arm64'):
        return False
    if re.search(r':(linux|windows)', name) or 'osx-x86_64' in name:
        return False
    applies = True
    for rule in library.get('rules', []):
        system = rule.get('os', {}).get('name')
        if rule['action'] == 'allow':
            applies = system in (None, 'osx')
        elif system == 'osx':
            applies = False
    return applies


def launch_command(version, game, glue, world, natives):
    """The launcher's command for `version` (a Fabric profile inherits the
    game's), with LWJGL pointed at the glue."""
    profile = version_json(version)
    chain = [profile]
    while 'inheritsFrom' in chain[-1]:
        chain.append(version_json(chain[-1]['inheritsFrom']))
    base = chain[-1]
    classpath = []
    for entry in chain:
        for library in entry['libraries']:
            path = library_path(library['name'])
            if library_applies(library) and os.path.exists(path) and path not in classpath:
                classpath.append(path)
    classpath.append(f"{MINECRAFT}/versions/{base['id']}/{base['id']}.jar")
    component = base['javaVersion']['component']
    java = f'{MINECRAFT}/runtime/{component}/mac-os-arm64/{component}/jre.bundle/Contents/Home/bin/java'
    jvm = [a for entry in chain for a in entry.get('arguments', {}).get('jvm', []) if isinstance(a, str) and a.startswith('-D') and '${' not in a]
    return [java, '-XstartOnFirstThread', '-Xms1G', '-Xmx4G', '-XX:+UseZGC', '-XX:StackShadowPages=32',
            '--enable-native-access=ALL-UNNAMED', '--add-exports', 'java.base/jdk.internal.misc=ALL-UNNAMED',
            f'-Djava.library.path={natives}/java', f'-Djna.tmpdir={natives}/jna',
            f'-Dorg.lwjgl.system.SharedLibraryExtractPath={natives}/lwjgl', f'-Dio.netty.native.workdir={natives}/netty',
            '-Dminecraft.launcher.brand=winemetalgl-shader-pack-tests', '-Dminecraft.launcher.version=1',
            f'-Dorg.lwjgl.sdl.libname={glue}/libSDL3.dylib', f'-Dorg.lwjgl.opengl.libname={glue}/libwmglhost.dylib',
            *jvm, '-cp', ':'.join(classpath), profile['mainClass'],
            # Offline: a single-player world needs no account.
            '--username', 'ShaderTest', '--uuid', '00000000000040008000000000000001', '--accessToken', '0',
            '--version', version, '--gameDir', game, '--assetsDir', f'{MINECRAFT}/assets',
            '--assetIndex', base['assetIndex']['id'], '--versionType', 'release', '--width', '1280', '--height', '720',
            '--quickPlaySingleplayer', world]


def write_png(path, width, height, rows):
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    raw = b''.join(b'\0' + row for row in rows)
    with open(path, 'wb') as out:
        out.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)) +
                  chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


def read_png(path):
    """A PNG write_png wrote: (width, height, rows)."""
    data = open(path, 'rb').read()
    width, height = struct.unpack('>II', data[16:24])
    at = data.index(b'IDAT')
    raw = zlib.decompress(data[at + 4:at + 4 + struct.unpack('>I', data[at - 4:at])[0]])
    return width, height, [raw[y * (width * 3 + 1) + 1:(y + 1) * (width * 3 + 1)] for y in range(height)]


def ppm_to_png(source, target, scale):
    data = open(source, 'rb').read()
    header = re.match(rb'P6\n(\d+) (\d+)\n255\n', data)
    width, height, pixels = int(header[1]), int(header[2]), data[header.end():]
    rows = [pixels[y * width * 3:(y + 1) * width * 3] for y in range(0, height - height % scale, scale)]
    if scale > 1:
        rows = [b''.join(row[x * 3:x * 3 + 3] for x in range(0, width - width % scale, scale)) for row in rows]
    write_png(target, width // scale, height // scale, rows)


def frame_number(path):
    return int(re.search(r'(\d+)\.\w+$', path)[1])


def setup(args):
    """The game folder: the launcher's mods and options, and a copy of one
    of its worlds, which every run starts from."""
    work, game = args.work, args.work + '/game'
    for folder in ('game/saves', 'game/shaderpacks', 'game/config', 'packs', 'runs', 'cache/pipelines'):
        os.makedirs(f'{work}/{folder}', exist_ok=True)
    shutil.copytree(f'{MINECRAFT}/mods', game + '/mods', dirs_exist_ok=True)
    for name in glob.glob(f'{MINECRAFT}/config/sodium*'):
        shutil.copy(name, game + '/config/')
    # A window that keeps drawing when it is not in front.
    replace = {'fullscreen': 'false', 'pauseOnLostFocus': 'false', 'enableVsync': 'false', 'inactivityFpsLimit': '"minimized"'}
    with open(game + '/options.txt', 'w') as out:
        for line in open(f'{MINECRAFT}/options.txt'):
            key = line.split(':', 1)[0]
            out.write(f'{key}:{replace[key]}\n' if key in replace else line)
    shutil.rmtree(work + '/world', ignore_errors=True)
    shutil.copytree(f'{MINECRAFT}/saves/{args.world}', work + '/world', ignore=shutil.ignore_patterns('session.lock'))
    print(f'set up {work} (world: {args.world})')


def fetch(args):
    """The latest release of each pack (a Modrinth project slug) into packs/."""
    slugs = args.slugs or [line.split()[0] for line in open(HERE + '/packs.txt') if line.strip() and not line.startswith('#')]
    for slug in slugs:
        request = urllib.request.Request(f'https://api.modrinth.com/v2/project/{slug}/version', headers={'User-Agent': AGENT})
        versions = json.load(urllib.request.urlopen(request))
        version = ([v for v in versions if v['version_type'] == 'release'] or versions)[0]
        file = ([f for f in version['files'] if f['primary']] or version['files'])[0]
        request = urllib.request.Request(file['url'], headers={'User-Agent': AGENT})
        with open(f'{args.work}/packs/{slug}.zip', 'wb') as out:
            shutil.copyfileobj(urllib.request.urlopen(request), out)
        print(f"{slug} {version['version_number']} ({file['size']} bytes)")


def run(args):
    work, game = args.work, args.work + '/game'
    enabled = args.pack != 'none'
    name = re.sub(r'[^A-Za-z0-9._-]+', '_', os.path.splitext(args.pack)[0]) + ('-' + args.tag if args.tag else '')
    out = f'{work}/runs/{name}'
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out + '/ppm')
    # The world as it was set up, and only this pack in the game's folder.
    shutil.rmtree(game + '/saves/World', ignore_errors=True)
    shutil.copytree(work + '/world', game + '/saves/World')
    for link in glob.glob(game + '/shaderpacks/*'):
        if os.path.islink(link):
            os.unlink(link)
    if enabled:
        os.symlink(f'{work}/packs/{args.pack}', f'{game}/shaderpacks/{args.pack}')
    with open(game + '/config/iris.properties', 'w') as properties:
        # enableDebugOptions: Iris writes the shaders it compiles to patched_shaders.
        properties.write('allowUnknownShaders=false\ncolorSpace=SRGB\ndisableUpdateMessage=true\nenableDebugOptions=true\n'
                         f'enableShaders={"true" if enabled else "false"}\nmaxShadowRenderDistance=32\n'
                         f'shaderPack={args.pack if enabled else ""}\n')
    environment = dict(os.environ)
    environment.update(WMGLHOST_DUMP=out + '/ppm', WMGLHOST_DUMP_EVERY=str(args.every), WMGLHOST_FRAMES=out + '/frames.txt',
                       WINEMETALGL_LOG_FILE=out + '/winemetalgl.log', WINEMETALGL_LOG='warn',
                       # The runs' caches stay in the work folder.
                       WINEMETALGL_PIPELINE_CACHE=work + '/cache/pipelines', WINEMETALGL_SHADER_CACHE='0')
    for setting in args.env:
        key, value = setting.split('=', 1)
        environment[key] = value
    natives = out + '/natives'
    for folder in ('java', 'jna', 'lwjgl', 'netty'):
        os.makedirs(f'{natives}/{folder}')
    command = launch_command(args.version, game, args.glue, 'World', natives)
    with open(out + '/stdout.log', 'w') as log:
        process = subprocess.Popen(command, cwd=game, env=environment, stdout=log, stderr=subprocess.STDOUT)
        deadline, code = time.time() + args.seconds, None
        while time.time() < deadline and code is None:
            time.sleep(1)
            code = process.poll()
        if code is None:
            process.send_signal(signal.SIGTERM)
            try:
                process.wait(15)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
    shutil.rmtree(natives, ignore_errors=True)
    shutil.copy(game + '/logs/latest.log', out + '/latest.log')
    if os.path.isdir(game + '/patched_shaders'):
        shutil.move(game + '/patched_shaders', out + '/patched')
    for crash in glob.glob(game + '/crash-reports/*'):
        shutil.move(crash, out)
    frames = sorted(glob.glob(out + '/ppm/*.ppm'), key=frame_number)
    for frame in frames[-3:]:
        ppm_to_png(frame, f'{out}/{os.path.basename(frame)[:-4]}.png', args.scale)
    shutil.rmtree(out + '/ppm')
    print(summary(out, name) + ('' if code is None else f' EXITED {code}'))
    for line in open(out + '/latest.log', errors='replace'):
        if re.search(r'ERROR\]|Failed to create shader|ShaderCompileException', line) and 'user properties' not in line and 'Realms' not in line:
            print('  ', line.rstrip()[:300])


def summary(out, name):
    log = open(out + '/latest.log', errors='replace').read() if os.path.exists(out + '/latest.log') else ''
    core = open(out + '/winemetalgl.log', errors='replace').read() if os.path.exists(out + '/winemetalgl.log') else ''
    times = [float(t) for t in open(out + '/frames.txt').read().split()] if os.path.exists(out + '/frames.txt') else []
    # The second half of the run: after the world and the shaders loaded.
    steps = sorted(b - a for a, b in zip(times[len(times) // 2:], times[len(times) // 2 + 1:]))
    median = steps[len(steps) // 2] * 1000 if steps else 0
    driver = 'ok' if 'WineMetalGL' in ''.join(re.findall(r'using drivers: .*', log)) else 'NO'
    pack = 'on' if re.search(r'Using shaderpack: \S', log) and 'disabling shaders' not in log else 'OFF'
    return (f'{name:32s} driver={driver} pack={pack} frames={len(times):5d} median={median:6.1f} ms '
            f'({1000 / median if median else 0:5.1f} fps) core errors={len(re.findall(" err   ", core))} warnings={len(re.findall(" warn  ", core))}')


def report(args):
    for out in sorted(glob.glob(f'{args.work}/runs/*-{args.tag}')):
        print(summary(out, os.path.basename(out)[:-len(args.tag) - 1]))


def sheet(args):
    """A contact sheet, three across, of each run's frame before the last
    (the last may show the game saving the world as it quits)."""
    width, height, columns, rows = 640, 360, 3, []
    blank = [b'\0' * width * 3] * height
    for first in range(0, len(args.runs), columns):
        images = []
        for name in args.runs[first:first + columns]:
            frames = sorted(glob.glob(f'{args.work}/runs/{name}/frame-*.png'), key=frame_number)
            if not frames:
                images.append(blank)
                continue
            w, h, pixels = read_png(frames[-2] if len(frames) > 1 else frames[-1])
            images.append([row[:width * 3].ljust(width * 3, b'\0') for row in pixels[:height]] + blank[:height - min(h, height)])
        images += [blank] * (columns - len(images))
        rows += [b''.join(image[y] for image in images) for y in range(height)]
    write_png(args.out, width * columns, len(rows), rows)
    print(args.out)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--work', required=True, help='the folder the runs write to')
    commands = parser.add_subparsers(dest='command', required=True)
    p = commands.add_parser('setup')
    p.add_argument('--world', default='New World', help="a world in the launcher's saves")
    p.set_defaults(function=setup)
    p = commands.add_parser('fetch')
    p.add_argument('slugs', nargs='*', help='Modrinth project slugs (default: packs.txt)')
    p.set_defaults(function=fetch)
    p = commands.add_parser('run')
    p.add_argument('pack', help="a file or folder in the work folder's packs, or none")
    p.add_argument('--tag', default='')
    p.add_argument('--seconds', type=int, default=75)
    p.add_argument('--every', type=int, default=250, help='frames between saved frames')
    p.add_argument('--scale', type=int, default=2, help='saved frames are 1/scale of the window')
    p.add_argument('--version', default='fabric-loader-0.20.1-26.3', help="a profile in the launcher's versions")
    p.add_argument('--glue', default=GLUE, help='the installed glue and core (install.sh)')
    p.add_argument('--env', action='append', default=[], metavar='K=V')
    p.set_defaults(function=run)
    p = commands.add_parser('report')
    p.add_argument('tag')
    p.set_defaults(function=report)
    p = commands.add_parser('sheet')
    p.add_argument('out')
    p.add_argument('runs', nargs='+')
    p.set_defaults(function=sheet)
    args = parser.parse_args()
    args.work = os.path.abspath(args.work)
    args.function(args)


if __name__ == '__main__':
    main()

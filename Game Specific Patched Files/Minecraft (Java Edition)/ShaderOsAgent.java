package winemetalgl.minecraft;

import java.lang.instrument.ClassFileTransformer;
import java.lang.instrument.Instrumentation;
import java.nio.charset.StandardCharsets;
import java.security.ProtectionDomain;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashSet;
import java.util.Set;

/**
 * Corrects what Minecraft: Java Edition and its mods take macOS to mean, while WineMetalGL renders them.
 *
 * Shader packs: Iris (and Oculus) give every pack one of MC_OS_MAC, MC_OS_LINUX and MC_OS_WINDOWS, from the system
 * Java reports. Packs take MC_OS_MAC to mean Apple's OpenGL 4.1 and turn features off (Complementary's colored
 * lighting stops with "not supported on Apple devices"), which is wrong on WineMetalGL's OpenGL 4.6. The constant in
 * Iris's StandardMacros becomes MC_OS_WINDOWS.
 *
 * Distant Horizons: its OpenGL renderer makes no shader for clouds, beacons and other boxes on macOS, and then uses
 * it in the same frame. The exception turns all of its rendering off. Its GenericObjectRenderer compares the system
 * with WINDOWS instead of MACOS, so it makes the shader as on other systems.
 *
 * Minecraft 26.3: copying a depth texture to a buffer, as Distant Horizons does each frame, leaves the shared read
 * framebuffer with glReadBuffer(GL_NONE). The next copy of a color texture (a screenshot, a new world's icon) is
 * then GL_INVALID_OPERATION, and the game ends. That glReadBuffer call is taken out, as Mojang did in 26.4.
 *
 * Each is changed as its class loads. Nothing else is: Java, LWJGL, Minecraft and its mods still see macOS.
 *
 *   -javaagent:wmgl-shader-os.jar
 *
 * It needs no mod and no mod loader's help, so it is the same for Fabric, Quilt, NeoForge and Forge.
 * Built for Java 8 and later, with no library but Java's own.
 */
public final class ShaderOsAgent implements ClassFileTransformer {
    private static final Set<String> ANNOUNCED = Collections.synchronizedSet(new HashSet<String>());

    public static void premain(String arguments, Instrumentation instrumentation) {
        instrumentation.addTransformer(new ShaderOsAgent());
    }

    @Override
    public byte[] transform(ClassLoader loader, String name, Class<?> redefined, ProtectionDomain domain, byte[] bytes) {
        if (name == null) {
            return null;
        }
        try {
            // net/irisshaders/iris/gl/shader/StandardMacros, and net/coderbot/iris/... before Iris 1.7
            if (name.endsWith("/StandardMacros") && name.contains("/iris/")) {
                return announce(replaceConstant(bytes, ascii("MC_OS_MAC"), ascii("MC_OS_WINDOWS")),
                        "Shader packs are told MC_OS_WINDOWS, not MC_OS_MAC: WineMetalGL renders with OpenGL 4.6.");
            }
            // .../common/render/openGl/generic/GlGenericObjectRenderer in 3.x, .../GenericObjectRenderer before
            if (name.startsWith("com/seibel/distanthorizons/") && name.endsWith("GenericObjectRenderer")) {
                return announce(replaceConstant(bytes, ascii("MACOS"), ascii("WINDOWS")),
                        "Distant Horizons draws clouds and beacons as on other systems: WineMetalGL renders with "
                        + "OpenGL 4.6.");
            }
            if (name.equals("com/mojang/renderpearl/backend/opengl/GlCommandEncoder")) {
                return announce(removeReadBufferNone(bytes),
                        "Minecraft's depth copies leave the read buffer alone, as in 26.4.");
            }
        } catch (RuntimeException error) {
            // a class file this doesn't understand loads as it is
        }
        return null;
    }

    private static byte[] ascii(String text) {
        return text.getBytes(StandardCharsets.US_ASCII);
    }

    /** Says once what was changed; nothing when nothing was. */
    private static byte[] announce(byte[] patched, String message) {
        if (patched != null && ANNOUNCED.add(message)) {
            System.out.println("[WineMetalGL] " + message);
        }
        return patched;
    }

    /**
     * The class file with one UTF-8 constant replaced, or null when it has no such constant. Only the constant pool
     * is read: nothing in a class file points into it by offset, so a constant of another length needs no other
     * change.
     */
    static byte[] replaceConstant(byte[] file, byte[] from, byte[] to) {
        int[] pool = constantPool(file);
        int index = pool == null ? 0 : utf8(file, pool, from);
        if (index == 0) {
            return null;
        }
        int at = pool[index];
        byte[] result = new byte[file.length - from.length + to.length];
        System.arraycopy(file, 0, result, 0, at + 1);
        result[at + 1] = (byte) (to.length >> 8);
        result[at + 2] = (byte) to.length;
        System.arraycopy(to, 0, result, at + 3, to.length);
        int rest = at + 3 + from.length;
        System.arraycopy(file, rest, result, at + 3 + to.length, file.length - rest);
        return result;
    }

    /**
     * The class file with its one GlStateManager._glReadBuffer(0) (iconst_0, invokestatic) replaced by four nops, or
     * null when it has none, or more than the one this knows.
     */
    static byte[] removeReadBufferNone(byte[] file) {
        int[] pool = constantPool(file);
        int name = pool == null ? 0 : utf8(file, pool, ascii("_glReadBuffer"));
        int method = 0;
        for (int index = 1; name != 0 && index < pool.length - 1; index++) {
            // a Methodref whose NameAndType has that name
            if (pool[index] != 0 && file[pool[index]] == 10 && u2(file, pool[u2(file, pool[index] + 3)] + 1) == name) {
                method = index;
            }
        }
        if (method == 0) {
            return null;
        }
        byte[] call = {0x03, (byte) 0xB8, (byte) (method >> 8), (byte) method};
        int found = -1;
        for (int at = pool[pool.length - 1]; at <= file.length - call.length; at++) {
            if (matches(file, at, call)) {
                if (found >= 0) {
                    return null;
                }
                found = at;
            }
        }
        if (found < 0) {
            return null;
        }
        byte[] result = file.clone();
        Arrays.fill(result, found, found + call.length, (byte) 0);
        return result;
    }

    /** Where each constant starts (0 for an unused index), then where the pool ends; null for no class file. */
    private static int[] constantPool(byte[] file) {
        if (file.length < 10 || u2(file, 0) != 0xCAFE || u2(file, 2) != 0xBABE) {
            return null;
        }
        int count = u2(file, 8);
        int[] pool = new int[count + 1];
        int at = 10;
        for (int index = 1; index < count; index++) {
            pool[index] = at;
            switch (file[at] & 0xFF) {
                case 1: // Utf8
                    at += 3 + u2(file, at + 1);
                    break;
                case 3: case 4: case 9: case 10: case 11: case 12: case 17: case 18:
                    at += 5;
                    break;
                case 5: case 6: // Long and Double take two entries
                    at += 9;
                    index++;
                    break;
                case 7: case 8: case 16: case 19: case 20:
                    at += 3;
                    break;
                case 15: // MethodHandle
                    at += 4;
                    break;
                default:
                    return null;
            }
        }
        pool[count] = at;
        return pool;
    }

    /** The index of a UTF-8 constant, or 0. */
    private static int utf8(byte[] file, int[] pool, byte[] value) {
        for (int index = 1; index < pool.length - 1; index++) {
            int at = pool[index];
            if (at != 0 && file[at] == 1 && u2(file, at + 1) == value.length && matches(file, at + 3, value)) {
                return index;
            }
        }
        return 0;
    }

    private static int u2(byte[] file, int at) {
        return (file[at] & 0xFF) << 8 | (file[at + 1] & 0xFF);
    }

    private static boolean matches(byte[] file, int at, byte[] value) {
        for (int index = 0; index < value.length; index++) {
            if (file[at + index] != value[index]) {
                return false;
            }
        }
        return true;
    }
}

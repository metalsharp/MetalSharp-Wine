package winemetalgl.minecraft;

import java.lang.instrument.ClassFileTransformer;
import java.lang.instrument.Instrumentation;
import java.nio.charset.StandardCharsets;
import java.security.ProtectionDomain;

/**
 * Tells shader packs they run on Windows while WineMetalGL renders Minecraft: Java Edition.
 *
 * Iris (and Oculus) give every shader pack one of MC_OS_MAC, MC_OS_LINUX and MC_OS_WINDOWS, from the system Java
 * reports. Packs take MC_OS_MAC to mean Apple's OpenGL 4.1 and turn features off (Complementary's colored lighting
 * stops with "not supported on Apple devices"), which is wrong on WineMetalGL's OpenGL 4.6. This agent rewrites that
 * one constant in Iris's StandardMacros as the class loads, so the pack is told MC_OS_WINDOWS. Nothing else changes:
 * Java, LWJGL, Minecraft and its mods still see macOS.
 *
 *   -javaagent:wmgl-shader-os.jar
 *
 * It needs no mod and no mod loader's help, so it is the same for Fabric, Quilt and anything else Iris runs on.
 * Built for Java 8 and later, with no library but Java's own.
 */
public final class ShaderOsAgent implements ClassFileTransformer {
    private static final byte[] MAC = "MC_OS_MAC".getBytes(StandardCharsets.US_ASCII);
    private static final byte[] WINDOWS = "MC_OS_WINDOWS".getBytes(StandardCharsets.US_ASCII);
    private volatile boolean announced;

    public static void premain(String arguments, Instrumentation instrumentation) {
        instrumentation.addTransformer(new ShaderOsAgent());
    }

    @Override
    public byte[] transform(ClassLoader loader, String name, Class<?> redefined, ProtectionDomain domain, byte[] bytes) {
        // net/irisshaders/iris/gl/shader/StandardMacros, and net/coderbot/iris/... before Iris 1.7
        if (name == null || !name.endsWith("/StandardMacros") || !name.contains("/iris/")) {
            return null;
        }
        try {
            byte[] patched = replaceConstant(bytes, MAC, WINDOWS);
            if (patched != null && !announced) {
                announced = true;
                System.out.println("[WineMetalGL] Shader packs are told MC_OS_WINDOWS, not MC_OS_MAC: "
                        + "WineMetalGL renders with OpenGL 4.6.");
            }
            return patched;
        } catch (RuntimeException error) {
            // a class file this doesn't understand loads as it is
            return null;
        }
    }

    /**
     * The class file with one UTF-8 constant replaced, or null when it has no such constant. Only the constant pool
     * is read: nothing in a class file points into it by offset, so a constant of another length needs no other
     * change.
     */
    static byte[] replaceConstant(byte[] file, byte[] from, byte[] to) {
        if (file.length < 10 || u2(file, 0) != 0xCAFE || u2(file, 2) != 0xBABE) {
            return null;
        }
        int count = u2(file, 8);
        int at = 10;
        for (int index = 1; index < count; index++) {
            switch (file[at] & 0xFF) {
                case 1: // Utf8
                    int length = u2(file, at + 1);
                    if (length == from.length && matches(file, at + 3, from)) {
                        byte[] result = new byte[file.length - from.length + to.length];
                        System.arraycopy(file, 0, result, 0, at + 1);
                        result[at + 1] = (byte) (to.length >> 8);
                        result[at + 2] = (byte) to.length;
                        System.arraycopy(to, 0, result, at + 3, to.length);
                        int rest = at + 3 + length;
                        System.arraycopy(file, rest, result, at + 3 + to.length, file.length - rest);
                        return result;
                    }
                    at += 3 + length;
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
        return null;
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

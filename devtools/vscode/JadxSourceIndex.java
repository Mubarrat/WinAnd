import jadx.api.JadxArgs;
import jadx.api.JadxDecompiler;
import jadx.api.JavaClass;

import java.io.BufferedWriter;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Map;

// Original WinAnd integration using the public JADX API. Reconstructed
// source lines are exported with the original DEX debug line mapping, not
// assumed to be equal. An index is an inspection aid, never bytecode proof.
class JadxSourceIndex {
    public static void main(String[] args) throws Exception {
        if (args.length != 2) throw new IllegalArgumentException("Usage: JadxSourceIndex INPUT OUTPUT_DIR");
        Path input = Path.of(args[0]).toAbsolutePath();
        Path output = Path.of(args[1]).toAbsolutePath();
        Files.createDirectories(output);
        JadxArgs config = new JadxArgs();
        config.setInputFile(input.toFile());
        config.setOutDir(output.toFile());
        config.setSkipResources(true);
        config.setDebugInfo(true);
        config.setDeobfuscationOn(false);
        config.setUseSourceNameAsClassAlias(false);
        config.setThreadsCount(Math.max(1, Math.min(4, Runtime.getRuntime().availableProcessors())));
        Path partial = output.resolve("winand-jadx-index.tsv.partial");
        int classes = 0;
        long lines = 0;
        try (JadxDecompiler decompiler = new JadxDecompiler(config);
             BufferedWriter index = Files.newBufferedWriter(partial, StandardCharsets.UTF_8)) {
            decompiler.load();
            index.write("WINAND_JADX_SOURCE_V1\n");
            for (JavaClass cls : decompiler.getClasses()) {
                if (++classes > 50000) throw new IllegalStateException("JADX index class limit exceeded");
                String signature = "L" + cls.getRawName().replace('.', '/') + ";";
                if (signature.indexOf('\t') >= 0 || signature.indexOf('\n') >= 0 || signature.indexOf('\r') >= 0) continue;
                var code = cls.getCodeInfo();
                String text = code.getCodeStr();
                if (text.getBytes(StandardCharsets.UTF_8).length > 2 * 1024 * 1024 - 128) continue;
                Map<Integer,Integer> mappings = code.getCodeMetadata().getLineMapping();
                if (mappings.isEmpty()) continue;
                String filename = "class-" + classes + ".java";
                Files.writeString(output.resolve(filename), "// WinAnd JADX reconstructed source (inspection only)\n" + text, StandardCharsets.UTF_8);
                int count = text.split("\\R", -1).length;
                for (var entry : mappings.entrySet()) {
                    int generated = entry.getKey();
                    int original = entry.getValue();
                    if (generated < 1 || generated > count || original < 1) continue;
                    if (++lines > 1000000) throw new IllegalStateException("JADX index line limit exceeded");
                    index.write(signature + "\t" + filename + "\t" + original + "\t" + (generated + 1) + "\n");
                }
            }
        }
        Files.move(partial, output.resolve("winand-jadx-index.tsv"));
    }
}

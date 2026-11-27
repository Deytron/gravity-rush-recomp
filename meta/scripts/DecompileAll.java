// Parallel decompilation of all functions in Gravity Rush (PCSA00011) into
// meta/decomp\decomp_000.c, decomp_001.c, ... (~1000 functions/file).
//@category GravityRush
//@runtime Java

import java.io.*;
import java.math.BigInteger;
import java.nio.charset.StandardCharsets;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.AtomicInteger;

import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileOptions;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.lang.Register;
import ghidra.program.model.listing.*;
import ghidra.util.task.TaskMonitor;

public class DecompileAll extends GhidraScript {

    private static final String DECOMP_DIR = System.getProperty("gr.meta", "meta") + "/decomp";
    private static final int FUNCS_PER_FILE = 1000;
    private static final int NUM_THREADS = 12;
    private static final int TIMEOUT_SECS = 60;
    private static final long TEXT_START = 0x81000000L;
    private static final long TEXT_END   = 0x815253c8L;

    @Override
    public void run() throws Exception {
        File outDir = new File(DECOMP_DIR);
        if (!outDir.exists() && !outDir.mkdirs()) {
            throw new IOException("Failed to create " + DECOMP_DIR);
        }
        // Clean any previous decomp_*.c files
        File[] old = outDir.listFiles((d, name) -> name.startsWith("decomp_") && name.endsWith(".c"));
        if (old != null) {
            for (File f : old) f.delete();
        }

        FunctionManager funcMgr = currentProgram.getFunctionManager();
        ProgramContext progCtx = currentProgram.getProgramContext();
        Register tmodeReg = currentProgram.getRegister("TMode");

        List<Function> funcs = new ArrayList<>();
        FunctionIterator fit = funcMgr.getFunctions(true);
        while (fit.hasNext()) {
            Function f = fit.next();
            if (f.isExternal()) continue;
            long a = f.getEntryPoint().getOffset();
            if (a < TEXT_START || a >= TEXT_END) continue;
            funcs.add(f);
        }
        funcs.sort(Comparator.comparingLong(f -> f.getEntryPoint().getOffset()));

        final int total = funcs.size();
        final long[] funcAddrs = new long[total];
        final boolean[] funcThumbs = new boolean[total];
        final long[] funcSizes = new long[total];
        final String[] funcNames = new String[total];
        for (int i = 0; i < total; i++) {
            Function f = funcs.get(i);
            Address entry = f.getEntryPoint();
            funcAddrs[i] = entry.getOffset() & ~1L;
            BigInteger tm = progCtx.getValue(tmodeReg, entry, false);
            funcThumbs[i] = (tm != null && tm.intValue() != 0);
            funcSizes[i] = f.getBody().getNumAddresses();
            funcNames[i] = f.getName();
        }
        println("=== DecompileAll start: " + total + " functions using " + NUM_THREADS + " threads ===");

        final String[] outputs = new String[total];
        final AtomicInteger doneCount = new AtomicInteger(0);
        final AtomicInteger failCount = new AtomicInteger(0);
        final AtomicInteger nextIdx = new AtomicInteger(0);
        final long startMs = System.currentTimeMillis();

        ExecutorService pool = Executors.newFixedThreadPool(NUM_THREADS);
        List<Future<?>> futures = new ArrayList<>();

        for (int t = 0; t < NUM_THREADS; t++) {
            futures.add(pool.submit(() -> {
                DecompInterface decomp = new DecompInterface();
                try {
                    DecompileOptions opts = new DecompileOptions();
                    opts.grabFromProgram(currentProgram);
                    decomp.setOptions(opts);
                    decomp.toggleCCode(true);
                    decomp.toggleSyntaxTree(false);
                    decomp.setSimplificationStyle("decompile");
                    if (!decomp.openProgram(currentProgram)) {
                        println("ERROR: DecompInterface.openProgram failed on worker thread");
                        return;
                    }

                    while (!monitor.isCancelled()) {
                        int idx = nextIdx.getAndIncrement();
                        if (idx >= total) break;

                        Function f = funcs.get(idx);
                        long ea = funcAddrs[idx];
                        boolean thumb = funcThumbs[idx];
                        long sz = funcSizes[idx];
                        String fname = funcNames[idx];

                        StringBuilder sb = new StringBuilder();
                        sb.append(String.format(
                            "/* ==========================================================================\n" +
                            " * Function: %s\n" +
                            " * Address:  0x%08x (%s, size: %d bytes)\n" +
                            " * ========================================================================== */\n",
                            fname, ea, thumb ? "Thumb" : "ARM", sz));

                        try {
                            DecompileResults res = decomp.decompileFunction(f, TIMEOUT_SECS, TaskMonitor.DUMMY);
                            if (res != null && res.decompileCompleted() && res.getDecompiledFunction() != null) {
                                String c = res.getDecompiledFunction().getC();
                                if (c != null && !c.isEmpty()) {
                                    sb.append(c);
                                    if (!c.endsWith("\n")) sb.append("\n");
                                } else {
                                    failCount.incrementAndGet();
                                    sb.append("// [DECOMP EMPTY]\n\n");
                                }
                            } else {
                                failCount.incrementAndGet();
                                String err = (res != null) ? res.getErrorMessage() : "null result";
                                if (err != null) err = err.replace("\r", " ").replace("\n", " ");
                                sb.append("// [DECOMP FAILED: " + err + "]\n\n");
                            }
                        } catch (Exception ex) {
                            failCount.incrementAndGet();
                            sb.append("// [DECOMP EXCEPTION: " + ex.getMessage() + "]\n\n");
                        }

                        outputs[idx] = sb.toString();
                        int done = doneCount.incrementAndGet();
                        if (done % 1000 == 0 || done == total) {
                            long elapsed = (System.currentTimeMillis() - startMs) / 1000;
                            println(String.format("Decompiled %d / %d (failed=%d, elapsed=%ds)",
                                done, total, failCount.get(), elapsed));
                        }
                    }
                } finally {
                    decomp.dispose();
                }
            }));
        }

        pool.shutdown();
        for (Future<?> fut : futures) {
            fut.get();
        }

        // Write chunked files: decomp_000.c, decomp_001.c, ...
        int fileIdx = 0;
        for (int start = 0; start < total; start += FUNCS_PER_FILE) {
            int end = Math.min(start + FUNCS_PER_FILE, total);
            long firstAddr = funcs.get(start).getEntryPoint().getOffset() & ~1L;
            long lastAddr = funcs.get(end - 1).getEntryPoint().getOffset() & ~1L;
            File outFile = new File(outDir, String.format("decomp_%03d.c", fileIdx));
            try (BufferedWriter bw = new BufferedWriter(new OutputStreamWriter(
                    new FileOutputStream(outFile), StandardCharsets.UTF_8), 1 << 16)) {
                bw.write(String.format(
                    "/* Gravity Rush (PCSA00011) eboot.bin.elf — Decompiled Chunk %03d\n" +
                    " * Functions %d..%d (%d functions), Address range 0x%08x..0x%08x\n" +
                    " */\n\n",
                    fileIdx, start, end - 1, end - start, firstAddr, lastAddr));
                for (int i = start; i < end; i++) {
                    if (outputs[i] != null) {
                        bw.write(outputs[i]);
                        bw.write("\n");
                    }
                }
            }
            fileIdx++;
        }

        long totalSec = (System.currentTimeMillis() - startMs) / 1000;
        println(String.format("=== DecompileAll done: %d functions -> %d files (failed=%d, %ds) ===",
            total, fileIdx, failCount.get(), totalSec));
    }
}

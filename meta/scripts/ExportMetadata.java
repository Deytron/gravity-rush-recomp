// Exports machine-readable metadata from Ghidra for Gravity Rush (PCSA00011):
//   - functions_ghidra.json (every in-memory function, sorted, addr/thumb/size/name + body info)
//   - jumptables_ghidra.json (every computed jump / switch table found by Ghidra + unresolved)
//   - imports_ghidra.json (import symbols/properties resolved by VitaLoaderRedux + NID Resolution)
//@category GravityRush
//@runtime Java

import java.io.*;
import java.math.BigInteger;
import java.nio.charset.StandardCharsets;
import java.util.*;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.lang.Register;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.*;
import ghidra.program.model.util.ObjectPropertyMap;
import vitaloaderredux.loader.ArmElfPrxLoader;
import vitaloaderredux.misc.ImportExportProperty;

public class ExportMetadata extends GhidraScript {

    private static final String OUT_DIR = System.getProperty("gr.meta", "meta");
    private static final long TEXT_START = 0x81000000L;
    private static final long CODE_END   = 0x8147e850L;
    private static final long STUB_END   = 0x81480740L;

    private static String jsonStr(String s) {
        if (s == null) return "null";
        StringBuilder sb = new StringBuilder("\"");
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            switch (c) {
                case '"':  sb.append("\\\""); break;
                case '\\': sb.append("\\\\"); break;
                case '\b': sb.append("\\b"); break;
                case '\f': sb.append("\\f"); break;
                case '\n': sb.append("\\n"); break;
                case '\r': sb.append("\\r"); break;
                case '\t': sb.append("\\t"); break;
                default:
                    if (c < 0x20) {
                        sb.append(String.format("\\u%04x", (int) c));
                    } else {
                        sb.append(c);
                    }
            }
        }
        sb.append("\"");
        return sb.toString();
    }

    private String classifyJumpKind(Instruction insn) {
        String mnem = insn.getMnemonicString().toLowerCase();
        String repr = insn.toString().toLowerCase();
        if (mnem.startsWith("tbb")) return "tbb";
        if (mnem.startsWith("tbh")) return "tbh";
        if (mnem.startsWith("ldr") && repr.contains("pc")) return "ldr_pc";
        if ((mnem.startsWith("add") || mnem.startsWith("sub")) && repr.contains("pc")) return "add_pc";
        return "other";
    }

    private boolean isReturnLike(Instruction insn) {
        FlowType ft = insn.getFlowType();
        if (ft.isTerminal()) return true;
        String mnem = insn.getMnemonicString().toLowerCase();
        String repr = insn.toString().toLowerCase().replaceAll("\\s+", " ");
        if (mnem.equals("bx") && repr.endsWith(" lr")) return true;
        if (mnem.startsWith("pop") && repr.contains("pc")) return true;
        if (mnem.startsWith("ldm") && repr.contains("sp") && repr.contains("pc")) return true;
        if (mnem.startsWith("ldr") && repr.contains("pc") && repr.contains("[sp")) return true;
        if (mnem.startsWith("mov") && (repr.contains("pc,lr") || repr.contains("pc, lr"))) return true;
        return false;
    }

    @Override
    public void run() throws Exception {
        FunctionManager funcMgr = currentProgram.getFunctionManager();
        Listing listing = currentProgram.getListing();
        ProgramContext progCtx = currentProgram.getProgramContext();
        Register tmodeReg = currentProgram.getRegister("TMode");
        ReferenceManager refMgr = currentProgram.getReferenceManager();
        AddressSpace space = currentProgram.getAddressFactory().getDefaultAddressSpace();

        // ------------------------------------------------------------------
        // 1. Export functions_ghidra.json
        // ------------------------------------------------------------------
        List<Function> funcs = new ArrayList<>();
        FunctionIterator fit = funcMgr.getFunctions(true);
        while (fit.hasNext()) {
            Function f = fit.next();
            if (f.isExternal()) continue;
            long a = f.getEntryPoint().getOffset();
            if (a < TEXT_START || a >= 0x815253c8L) continue;
            funcs.add(f);
        }
        funcs.sort(Comparator.comparingLong(f -> f.getEntryPoint().getOffset()));

        int thumbCount = 0, armCount = 0;
        try (PrintWriter pw = new PrintWriter(new OutputStreamWriter(
                new FileOutputStream(new File(OUT_DIR, "functions_ghidra.json")), StandardCharsets.UTF_8))) {
            pw.println("[");
            for (int i = 0; i < funcs.size(); i++) {
                Function f = funcs.get(i);
                Address entry = f.getEntryPoint();
                long ea = entry.getOffset() & ~1L;
                BigInteger tm = progCtx.getValue(tmodeReg, entry, false);
                boolean thumb = (tm != null && tm.intValue() != 0);
                if (thumb) thumbCount++; else armCount++;

                AddressSetView body = f.getBody();
                long bodyBytes = body.getNumAddresses();
                long spanBytes = body.getMaxAddress().getOffset() - entry.getOffset() + 1;
                String name = f.getName();
                boolean isStub = (ea >= CODE_END && ea < STUB_END);

                pw.printf("  {\"addr\": %d, \"thumb\": %s, \"size\": %d, \"span\": %d, \"name\": %s, \"is_stub\": %s}%s%n",
                    ea,
                    thumb ? "true" : "false",
                    bodyBytes,
                    spanBytes,
                    jsonStr(name),
                    isStub ? "true" : "false",
                    (i + 1 < funcs.size()) ? "," : "");
            }
            pw.println("]");
        }
        println("Exported functions_ghidra.json: total=" + funcs.size() + " (thumb=" + thumbCount + ", arm=" + armCount + ")");

        // ------------------------------------------------------------------
        // 2. Export imports_ghidra.json (for cross-check with ELF parser)
        // ------------------------------------------------------------------
        ObjectPropertyMap<ImportExportProperty> iepMap = ArmElfPrxLoader.getImportExportPropertyMap(currentProgram);
        List<String> impLines = new ArrayList<>();
        if (iepMap != null) {
            Address a = iepMap.getFirstPropertyAddress();
            while (a != null) {
                ImportExportProperty iep = iepMap.get(a);
                String primaryName = null;
                Function fn = funcMgr.getFunctionAt(a);
                if (fn != null) {
                    primaryName = fn.getName();
                } else {
                    Symbol sym = currentProgram.getSymbolTable().getPrimarySymbol(a);
                    if (sym != null) primaryName = sym.getName();
                }
                impLines.add(String.format(
                    "  {\"addr\": %d, \"type\": %s, \"kind\": %s, \"library\": %s, \"nid\": \"0x%08X\", \"ghidra_name\": %s}",
                    a.getOffset(),
                    jsonStr(iep.getType().name()),
                    jsonStr(iep.getKind().name()),
                    jsonStr(iep.getLibraryName()),
                    iep.getNID(),
                    jsonStr(primaryName)
                ));
                a = iepMap.getNextPropertyAddress(a);
            }
        }
        try (PrintWriter pw = new PrintWriter(new OutputStreamWriter(
                new FileOutputStream(new File(OUT_DIR, "imports_ghidra.json")), StandardCharsets.UTF_8))) {
            pw.println("[");
            for (int i = 0; i < impLines.size(); i++) {
                pw.println(impLines.get(i) + (i + 1 < impLines.size() ? "," : ""));
            }
            pw.println("]");
        }
        println("Exported imports_ghidra.json: " + impLines.size() + " entries");

        // ------------------------------------------------------------------
        // 3. Export jumptables_ghidra.json (all computed jumps in code)
        // ------------------------------------------------------------------
        List<String> tableEntries = new ArrayList<>();
        List<Long> unresolved = new ArrayList<>();
        List<String> indirectTailCalls = new ArrayList<>();

        InstructionIterator iit = listing.getInstructions(space.getAddress(TEXT_START), true);
        while (iit.hasNext() && !monitor.isCancelled()) {
            Instruction insn = iit.next();
            long ia = insn.getAddress().getOffset();
            if (ia >= CODE_END) break;

            FlowType ft = insn.getFlowType();
            String mnem = insn.getMnemonicString().toLowerCase();
            boolean isTbbTbh = mnem.startsWith("tbb") || mnem.startsWith("tbh");
            boolean isComputedJump = (ft.isJump() && ft.isComputed()) || isTbbTbh;

            // Also catch pc-modifying instructions that Ghidra didn't mark as jump/return
            if (!isComputedJump && !ft.isCall() && !isReturnLike(insn)) {
                String repr = insn.toString().toLowerCase();
                if ((mnem.startsWith("ldr") || mnem.startsWith("add") || mnem.startsWith("mov"))
                        && (repr.startsWith(mnem + " pc,") || repr.startsWith(mnem + " pc "))) {
                    isComputedJump = true;
                }
            }

            if (!isComputedJump || isReturnLike(insn)) {
                continue;
            }

            // Collect resolved jump targets from flows + COMPUTED_JUMP references
            TreeSet<Long> targets = new TreeSet<>();
            for (Address fl : insn.getFlows()) {
                long to = fl.getOffset() & ~1L;
                if (to >= TEXT_START && to < STUB_END) {
                    targets.add(to);
                }
            }
            for (Reference r : refMgr.getReferencesFrom(insn.getAddress())) {
                RefType rt = r.getReferenceType();
                if (rt.isJump() || rt == RefType.COMPUTED_JUMP) {
                    long to = r.getToAddress().getOffset() & ~1L;
                    if (to >= TEXT_START && to < STUB_END) {
                        targets.add(to);
                    }
                }
            }

            String kind = classifyJumpKind(insn);
            Function owner = funcMgr.getFunctionContaining(insn.getAddress());
            long funcAddr = (owner != null) ? owner.getEntryPoint().getOffset() : 0L;

            if (!targets.isEmpty()) {
                StringBuilder tsb = new StringBuilder("[");
                int k = 0;
                for (Long t : targets) {
                    if (k++ > 0) tsb.append(", ");
                    tsb.append(t);
                }
                tsb.append("]");
                tableEntries.add(String.format(
                    "    {\"insn_addr\": %d, \"func_addr\": %d, \"kind\": %s, \"insn\": %s, \"targets\": %s}",
                    ia, funcAddr, jsonStr(kind), jsonStr(insn.toString()), tsb.toString()
                ));
            } else {
                // Distinguish bx rX indirect tail-call from genuine unresolved switch jumps
                if (mnem.equals("bx")) {
                    indirectTailCalls.add(String.format(
                        "    {\"insn_addr\": %d, \"func_addr\": %d, \"insn\": %s}",
                        ia, funcAddr, jsonStr(insn.toString())
                    ));
                } else {
                    unresolved.add(ia);
                }
            }
        }

        try (PrintWriter pw = new PrintWriter(new OutputStreamWriter(
                new FileOutputStream(new File(OUT_DIR, "jumptables_ghidra.json")), StandardCharsets.UTF_8))) {
            pw.println("{");
            pw.println("  \"tables\": [");
            for (int i = 0; i < tableEntries.size(); i++) {
                pw.println(tableEntries.get(i) + (i + 1 < tableEntries.size() ? "," : ""));
            }
            pw.println("  ],");
            pw.print("  \"unresolved\": [");
            for (int i = 0; i < unresolved.size(); i++) {
                if (i > 0) pw.print(", ");
                pw.print(unresolved.get(i));
            }
            pw.println("],");
            pw.println("  \"indirect_bx_jumps\": [");
            for (int i = 0; i < indirectTailCalls.size(); i++) {
                pw.println(indirectTailCalls.get(i) + (i + 1 < indirectTailCalls.size() ? "," : ""));
            }
            pw.println("  ]");
            pw.println("}");
        }
        println("Exported jumptables_ghidra.json: tables=" + tableEntries.size()
                + ", unresolved=" + unresolved.size()
                + ", indirect_bx=" + indirectTailCalls.size());
    }
}

// Post-auto-analysis function discovery for Gravity Rush (PCSA00011) eboot.bin.elf.
// Combines:
//   1. .ARM.exidx unwind table entries (exact compiler-emitted function starts + Thumb bit)
//   2. .rodata / .data 32-bit pointer scan into .text (with Thumb bit) + vtable targets
//   3. Direct BL / BLX call targets in disassembled code
//   4. Re-runs incremental Ghidra auto-analysis on newly created functions/code
//@category GravityRush
//@runtime Java

import java.math.BigInteger;
import java.util.*;

import ghidra.app.cmd.disassemble.ArmDisassembleCommand;
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.app.plugin.core.analysis.AutoAnalysisManager;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.data.PointerDataType;
import ghidra.program.model.lang.Register;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.symbol.*;

public class DiscoverFunctions extends GhidraScript {

    private static final long TEXT_START   = 0x81000000L;
    private static final long CODE_END     = 0x8147e850L; // import stubs start at 0x8147e850
    private static final long STUB_END     = 0x81480740L; // SceModuleInfo starts here
    private static final long EXIDX_START  = 0x81484f28L;
    private static final long EXIDX_END    = 0x814ae890L;
    private static final long RODATA_START = 0x814b363cL;
    private static final long RODATA_END   = 0x815253bcL;
    private static final long DATA_START   = 0x81526000L;
    private static final long DATA_END     = 0x815a76f4L;

    private AddressSpace space;
    private Memory mem;
    private Listing listing;
    private FunctionManager funcMgr;
    private ProgramContext progCtx;
    private Register tmodeReg;

    private Address addr(long off) {
        return space.getAddress(off);
    }

    private long[] exidxSorted;

    private long nextExidxAfter(long clean) {
        if (exidxSorted == null || exidxSorted.length == 0) return CODE_END;
        int idx = Arrays.binarySearch(exidxSorted, clean);
        int nextIdx = (idx >= 0) ? (idx + 1) : (-idx - 1);
        return (nextIdx < exidxSorted.length) ? exidxSorted[nextIdx] : CODE_END;
    }

    private boolean ensureFunction(long rawAddr, boolean isThumb, String reason, AddressSet newlyAdded) {
        long clean = rawAddr & ~1L;
        if (clean < TEXT_START || clean >= STUB_END) {
            return false;
        }
        Address a = addr(clean);
        if (funcMgr.getFunctionAt(a) != null) {
            return false;
        }

        // Check if this address is already inside an existing function body
        Function containing = funcMgr.getFunctionContaining(a);
        if (containing != null) {
            // Only split/create if authoritative (exidx or direct call)
            if (!reason.equals("exidx") && !reason.equals("bl_target")) {
                return false;
            }
        }

        try {
            // Clear any conflicting defined data overlapping [a, a+3] (e.g. false ASCII strings starting at a+1)
            Address clearEnd = addr(Math.min(clean + 15, nextExidxAfter(clean) - 1));
            DataIterator dit = listing.getDefinedData(new AddressSet(a, clearEnd), true);
            while (dit.hasNext()) {
                Data d = dit.next();
                listing.clearCodeUnits(d.getMinAddress(), d.getMaxAddress(), false);
            }
            Data existingData = listing.getDataContaining(a);
            if (existingData != null) {
                listing.clearCodeUnits(existingData.getMinAddress(), existingData.getMaxAddress(), false);
            }

            // If there is an existing instruction starting BEFORE a that overlaps a, clear it
            Instruction existingInsn = listing.getInstructionContaining(a);
            if (existingInsn != null && !existingInsn.getAddress().equals(a)) {
                listing.clearCodeUnits(existingInsn.getMinAddress(), existingInsn.getMaxAddress(), false);
            }

            Instruction insAt = listing.getInstructionAt(a);
            if (insAt != null) {
                BigInteger curTm = progCtx.getValue(tmodeReg, a, false);
                boolean curThumb = (curTm != null && curTm.intValue() != 0);
                if (curThumb != isThumb) {
                    listing.clearCodeUnits(insAt.getMinAddress(), insAt.getMaxAddress(), false);
                    insAt = null;
                }
            }

            if (insAt == null) {
                progCtx.setValue(tmodeReg, a, a, isThumb ? BigInteger.ONE : BigInteger.ZERO);
                ArmDisassembleCommand disCmd = new ArmDisassembleCommand(a, null, isThumb);
                disCmd.applyTo(currentProgram, monitor);
                insAt = listing.getInstructionAt(a);
            }

            if (insAt == null) {
                return false;
            }

            // If inside another function's body, trim [a, nextBound-1] out of the containing function first
            containing = funcMgr.getFunctionContaining(a);
            if (containing != null && !containing.getEntryPoint().equals(a)) {
                long nextBound = nextExidxAfter(clean);
                if (nextBound <= clean) nextBound = clean + insAt.getLength();
                AddressSet trimmed = new AddressSet(containing.getBody());
                trimmed.delete(a, addr(nextBound - 1));
                if (trimmed.contains(containing.getEntryPoint())) {
                    containing.setBody(trimmed);
                }
            }

            CreateFunctionCmd fnCmd = new CreateFunctionCmd(a);
            boolean ok = fnCmd.applyTo(currentProgram, monitor);
            if (!ok && funcMgr.getFunctionAt(a) == null) {
                Function f = createFunction(a, null);
                ok = (f != null);
            }
            if (funcMgr.getFunctionAt(a) != null) {
                newlyAdded.add(a);
                return true;
            }
        } catch (Exception e) {
            println("  WARN failed creating function at " + a + " (" + reason + "): " + e.getMessage());
        }
        return false;
    }

    @Override
    public void run() throws Exception {
        space = currentProgram.getAddressFactory().getDefaultAddressSpace();
        mem = currentProgram.getMemory();
        listing = currentProgram.getListing();
        funcMgr = currentProgram.getFunctionManager();
        progCtx = currentProgram.getProgramContext();
        tmodeReg = currentProgram.getRegister("TMode");

        int initialFuncs = funcMgr.getFunctionCount();
        println("=== DiscoverFunctions start: " + initialFuncs + " functions ===");

        AddressSet newlyAdded = new AddressSet();

        // ------------------------------------------------------------------
        // Pass 1: .ARM.exidx authoritative function table
        // ------------------------------------------------------------------
        List<long[]> exidxEntries = new ArrayList<>(22000);
        Set<Long> exidxSet = new HashSet<>(22000);
        for (long p = EXIDX_START; p < EXIDX_END; p += 8) {
            if (monitor.isCancelled()) break;
            int w0 = mem.getInt(addr(p));
            int off31 = w0 & 0x7FFFFFFF;
            if ((off31 & 0x40000000) != 0) {
                off31 -= 0x80000000;
            }
            long target = (p + (long) off31) & 0xFFFFFFFFL;
            if (target >= TEXT_START && target < CODE_END) {
                boolean thumb = (target & 1L) != 0;
                long clean = target & ~1L;
                if (exidxSet.add(clean)) {
                    exidxEntries.add(new long[] { clean, thumb ? 1L : 0L });
                }
            }
        }
        exidxSorted = new long[exidxEntries.size()];
        for (int i = 0; i < exidxEntries.size(); i++) {
            exidxSorted[i] = exidxEntries.get(i)[0];
        }
        Arrays.sort(exidxSorted);

        int addedExidx = 0;
        int failedExidx = 0;
        for (long[] e : exidxEntries) {
            if (monitor.isCancelled()) break;
            long clean = e[0];
            boolean thumb = (e[1] == 1L);
            if (funcMgr.getFunctionAt(addr(clean)) == null) {
                if (ensureFunction(clean, thumb, "exidx", newlyAdded)) {
                    addedExidx++;
                } else {
                    failedExidx++;
                }
            }
        }
        println("Pass 1 (.ARM.exidx): total entries=" + exidxSet.size()
                + ", newly created=" + addedExidx + ", failed=" + failedExidx);

        // ------------------------------------------------------------------
        // Pass 2: Scan .rodata and .data for 32-bit Thumb pointers into .text + vtables
        // ------------------------------------------------------------------
        int rodataPtrs = 0, dataPtrs = 0, addedPtrs = 0, vtablesMarked = 0;
        long[][] scanRanges = new long[][] {
            { RODATA_START, RODATA_END, 0 },
            { DATA_START, DATA_END, 1 }
        };
        for (long[] range : scanRanges) {
            long rStart = range[0];
            long rEnd = range[1];
            boolean isData = (range[2] == 1);
            int runLen = 0;
            long runStart = 0;

            for (long p = rStart; p + 4 <= rEnd; p += 4) {
                if (monitor.isCancelled()) break;
                long w = mem.getInt(addr(p)) & 0xFFFFFFFFL;
                boolean isCodeThumbPtr = (w >= TEXT_START && w < CODE_END && (w & 1L) == 1L);
                if (isCodeThumbPtr) {
                    long clean = w & ~1L;
                    if (isData) dataPtrs++; else rodataPtrs++;

                    // Only create function if either in exidx OR not colliding mid-function
                    if (funcMgr.getFunctionAt(addr(clean)) == null) {
                        if (exidxSet.contains(clean) || funcMgr.getFunctionContaining(addr(clean)) == null) {
                            if (ensureFunction(clean, true, isData ? "data_ptr" : "rodata_ptr", newlyAdded)) {
                                addedPtrs++;
                            }
                        }
                    }

                    // Track consecutive runs (vtables / function pointer tables)
                    if (funcMgr.getFunctionAt(addr(clean)) != null) {
                        if (runLen == 0) runStart = p;
                        runLen++;
                        // Add a data reference so Ghidra tracks vtable/pointer xrefs
                        Address fromA = addr(p);
                        Address toA = addr(clean);
                        currentProgram.getReferenceManager().addMemoryReference(
                            fromA, toA, RefType.DATA, SourceType.ANALYSIS, 0);
                    } else {
                        if (runLen >= 2) vtablesMarked++;
                        runLen = 0;
                    }
                } else {
                    if (runLen >= 2) vtablesMarked++;
                    runLen = 0;
                }
            }
            if (runLen >= 2) vtablesMarked++;
        }
        println("Pass 2 (.rodata/.data ptr scan): rodata_hits=" + rodataPtrs + ", data_hits=" + dataPtrs
                + ", newly created=" + addedPtrs + ", vtable/fptr runs=" + vtablesMarked);

        // ------------------------------------------------------------------
        // Pass 3: Direct BL / BLX call targets inside code that lack functions
        // ------------------------------------------------------------------
        int addedCalls = 0;
        InstructionIterator it = listing.getInstructions(addr(TEXT_START), true);
        while (it.hasNext() && !monitor.isCancelled()) {
            Instruction insn = it.next();
            long ia = insn.getAddress().getOffset();
            if (ia >= CODE_END) break;
            FlowType ft = insn.getFlowType();
            if (ft.isCall() && !ft.isComputed()) {
                for (Address target : insn.getFlows()) {
                    long ta = target.getOffset();
                    if (ta >= TEXT_START && ta < CODE_END && funcMgr.getFunctionAt(target) == null) {
                        String mnem = insn.getMnemonicString().toLowerCase();
                        boolean callerThumb = BigInteger.ONE.equals(progCtx.getValue(tmodeReg, insn.getAddress(), false));
                        boolean targetThumb = mnem.startsWith("blx") ? !callerThumb : callerThumb;
                        if (ensureFunction(ta, targetThumb, "bl_target", newlyAdded)) {
                            addedCalls++;
                        }
                    }
                }
            }
        }
        println("Pass 3 (direct BL/BLX targets): newly created=" + addedCalls);

        // ------------------------------------------------------------------
        // Pass 4: Fix any function body overlaps caused by splitting at exidx boundaries
        //         and run incremental auto-analysis on newly added functions
        // ------------------------------------------------------------------
        if (!newlyAdded.isEmpty()) {
            AddressSet fullBodies = new AddressSet();
            AddressIterator ai = newlyAdded.getAddresses(true);
            while (ai.hasNext()) {
                Address a = ai.next();
                Function f = funcMgr.getFunctionAt(a);
                if (f != null) {
                    fullBodies.add(f.getBody());
                } else {
                    fullBodies.add(a);
                }
            }
            println("Running incremental auto-analysis on " + newlyAdded.getNumAddresses()
                    + " newly discovered functions (" + fullBodies.getNumAddresses() + " bytes)...");
            AutoAnalysisManager aam = AutoAnalysisManager.getAnalysisManager(currentProgram);
            aam.reAnalyzeAll(fullBodies);
            aam.startAnalysis(monitor);
        }

        // Pass 5: One more sweep for any BL targets exposed by Pass 4 disassembly
        int addedPass5 = 0;
        AddressSet pass5Added = new AddressSet();
        InstructionIterator it2 = listing.getInstructions(addr(TEXT_START), true);
        while (it2.hasNext() && !monitor.isCancelled()) {
            Instruction insn = it2.next();
            long ia = insn.getAddress().getOffset();
            if (ia >= CODE_END) break;
            FlowType ft = insn.getFlowType();
            if (ft.isCall() && !ft.isComputed()) {
                for (Address target : insn.getFlows()) {
                    long ta = target.getOffset();
                    if (ta >= TEXT_START && ta < CODE_END && funcMgr.getFunctionAt(target) == null) {
                        String mnem = insn.getMnemonicString().toLowerCase();
                        boolean callerThumb = BigInteger.ONE.equals(progCtx.getValue(tmodeReg, insn.getAddress(), false));
                        boolean targetThumb = mnem.startsWith("blx") ? !callerThumb : callerThumb;
                        if (ensureFunction(ta, targetThumb, "bl_target", pass5Added)) {
                            addedPass5++;
                        }
                    }
                }
            }
        }
        if (!pass5Added.isEmpty()) {
            println("Pass 5 (second BL sweep): newly created=" + addedPass5 + ", re-analyzing...");
            analyzeChanges(currentProgram);
        }

        int finalFuncs = funcMgr.getFunctionCount();
        println("=== DiscoverFunctions done: " + initialFuncs + " -> " + finalFuncs + " functions ===");
    }
}

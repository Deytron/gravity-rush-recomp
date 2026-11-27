// Runs VitaLoaderRedux's NIDAnalyzer explicitly using VLR_DATABASE_PATH (meta/db.yml)
// so all import stubs and imported variables have their resolved symbol names in Ghidra.
//@category GravityRush
//@runtime Java

import ghidra.app.script.GhidraScript;
import ghidra.app.util.importer.MessageLog;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionManager;
import ghidra.program.model.symbol.Symbol;
import ghidra.program.model.util.ObjectPropertyMap;
import vitaloaderredux.analyzer.NIDAnalyzer;
import vitaloaderredux.loader.ArmElfPrxLoader;
import vitaloaderredux.misc.ImportExportProperty;

public class RunNIDResolution extends GhidraScript {
    @Override
    public void run() throws Exception {
        println("=== RunNIDResolution start ===");
        println("VLR_DATABASE_PATH = " + System.getenv("VLR_DATABASE_PATH"));

        NIDAnalyzer analyzer = new NIDAnalyzer();
        println("NIDAnalyzer.canAnalyze = " + analyzer.canAnalyze(currentProgram));

        MessageLog log = new MessageLog();
        boolean ok = analyzer.added(currentProgram, currentProgram.getMemory(), monitor, log);
        println("NIDAnalyzer.added returned: " + ok);
        if (log.hasMessages()) {
            println("NIDAnalyzer log:\n" + log.toString());
        }

        // Verify how many imports got renamed
        ObjectPropertyMap<ImportExportProperty> iepMap = ArmElfPrxLoader.getImportExportPropertyMap(currentProgram);
        FunctionManager funcMgr = currentProgram.getFunctionManager();
        int totalImp = 0, resolvedImp = 0;
        if (iepMap != null) {
            Address a = iepMap.getFirstPropertyAddress();
            while (a != null) {
                ImportExportProperty iep = iepMap.get(a);
                if (iep.getType() == ImportExportProperty.IEType.IMPORT) {
                    totalImp++;
                    String nm = null;
                    Function f = funcMgr.getFunctionAt(a);
                    if (f != null) {
                        nm = f.getName();
                    } else {
                        Symbol s = currentProgram.getSymbolTable().getPrimarySymbol(a);
                        if (s != null) nm = s.getName();
                    }
                    String sysName = String.format("%s_%08X", iep.getLibraryName(), iep.getNID());
                    if (nm != null && !nm.equals(sysName)) {
                        resolvedImp++;
                    }
                }
                a = iepMap.getNextPropertyAddress(a);
            }
        }
        println(String.format("=== RunNIDResolution done: %d / %d imports resolved ===", resolvedImp, totalImp));
    }
}

// Pre-analysis verification script for Gravity Rush Vita ELF import.
// Logs loader format, VLR_DATABASE_PATH, and active analyzer options.
//@category GravityRush
//@runtime Java

import ghidra.app.script.GhidraScript;
import ghidra.framework.options.Options;
import ghidra.program.model.listing.Program;

public class PreAnalysisCheck extends GhidraScript {
    @Override
    public void run() throws Exception {
        println("=== PreAnalysisCheck ===");
        println("Program: " + currentProgram.getName());
        println("Executable Format: " + currentProgram.getExecutableFormat());
        println("Language: " + currentProgram.getLanguageID());
        println("Image Base: " + currentProgram.getImageBase());
        println("VLR_DATABASE_PATH=" + System.getenv("VLR_DATABASE_PATH"));

        Options analysisOpts = currentProgram.getOptions(Program.ANALYSIS_PROPERTIES);
        for (String name : analysisOpts.getOptionNames()) {
            if (name.contains("NID") || name.contains("Switch") || name.contains("ARM") || name.contains("Aggressive")) {
                println("  Option: " + name + " = " + analysisOpts.getObject(name, null));
            }
        }
    }
}

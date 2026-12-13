// Pre-script: skip the slowest analyzer on a 14 MB library (it can be run later per function).
// @category nex5n
import ghidra.app.script.GhidraScript;

public class FastAnalysis extends GhidraScript {
    @Override
    public void run() throws Exception {
        setAnalysisOption(currentProgram, "Decompiler Parameter ID", "false");
        println("FastAnalysis: Decompiler Parameter ID off");
    }
}

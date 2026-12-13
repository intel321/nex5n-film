// Post-script: for each target, print the function's decompiled C and who calls it (direct calls,
// and data references such as vtable slots), then the same for the callers, up to a depth.
//
// Arguments: <out file> <depth> <target>...
//   a target is a file address in hex as readelf/objdump print it (the image base is added), or
//   str:<text> for the functions that use a string containing <text>.
// @category nex5n
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.data.StringDataInstance;
import ghidra.program.model.lang.Register;
import ghidra.program.model.listing.Data;
import ghidra.program.model.listing.DataIterator;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.Symbol;

import java.io.FileWriter;
import java.io.PrintWriter;
import java.math.BigInteger;
import java.util.HashSet;
import java.util.Set;

public class Trace extends GhidraScript {
    private DecompInterface dec;
    private PrintWriter out;
    private long base;
    private final Set<Address> printed = new HashSet<>();

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        out = new PrintWriter(new FileWriter(args[0]));
        int depth = Integer.parseInt(args[1]);
        base = currentProgram.getImageBase().getOffset();
        out.printf("image base 0x%x (addresses below are file addresses)%n", base);
        dec = new DecompInterface();
        dec.openProgram(currentProgram);
        for (int i = 2; i < args.length; i++) {
            if (args[i].startsWith("str:")) {
                byString(args[i].substring(4), depth);
            } else {
                trace(toAddr(Long.parseLong(args[i].replace("0x", ""), 16) + base), depth, 0);
            }
        }
        out.close();
    }

    private String fa(Address a) {
        return String.format("0x%x", a.getOffset() - base);
    }

    private Function functionAt(Address a) throws Exception {
        Function f = getFunctionContaining(a);
        if (f == null) {                        // not found by analysis: make one, as Thumb
            Register t = currentProgram.getRegister("TMode");
            if (t != null) {
                currentProgram.getProgramContext().setValue(t, a, a, BigInteger.ONE);
            }
            disassemble(a);
            f = createFunction(a, null);
        }
        return f;
    }

    private void trace(Address a, int depth, int level) throws Exception {
        String pad = "    ".repeat(level);
        Function f = functionAt(a);
        if (f == null) {
            out.printf("%s?? no function at %s%n", pad, fa(a));
            return;
        }
        Address e = f.getEntryPoint();
        out.printf("%n%s=== %s at %s%n", pad, f.getName(), fa(e));
        if (printed.add(e)) {
            DecompileResults r = dec.decompileFunction(f, 120, monitor);
            out.println(r.decompileCompleted() ? r.getDecompiledFunction().getC() : "(decompile failed)");
        } else {
            out.printf("%s(printed above)%n", pad);
            return;
        }
        if (depth <= 0) {
            return;
        }
        for (Reference ref : getReferencesTo(e)) {
            Address from = ref.getFromAddress();
            Function caller = getFunctionContaining(from);
            if (ref.getReferenceType().isCall() || ref.getReferenceType().isJump()) {
                out.printf("%s<- %s from %s in %s%n", pad, ref.getReferenceType(), fa(from),
                        caller == null ? "?" : caller.getName());
                if (caller != null) {
                    trace(caller.getEntryPoint(), depth - 1, level + 1);
                }
            } else {
                out.printf("%s<- %s at %s: %s%n", pad, ref.getReferenceType(), fa(from), label(from));
                if (caller != null) {           // a function pointer taken in code
                    trace(caller.getEntryPoint(), depth - 1, level + 1);
                } else {
                    tableUsers(from, pad);
                }
            }
        }
    }

    // A data reference (vtable or callback table): name the nearest label above it, and the code
    // that refers to that label (constructors, for a vtable).
    private String label(Address a) {
        for (int back = 0; back <= 0x400; back += 4) {
            Symbol s = getSymbolAt(a.subtract(back));
            if (s != null) {
                return s.getName(true) + (back == 0 ? "" : String.format(" + 0x%x", back));
            }
        }
        return "(no label within 0x400)";
    }

    private void tableUsers(Address slot, String pad) {
        for (int back = 0; back <= 0x400; back += 4) {
            Address t = slot.subtract(back);
            Reference[] refs = getReferencesTo(t);
            if (refs.length > 0) {
                for (Reference r : refs) {
                    Function f = getFunctionContaining(r.getFromAddress());
                    out.printf("%s   table start %s (slot +0x%x) used at %s in %s%n", pad, fa(t), back,
                            fa(r.getFromAddress()), f == null ? "?" : f.getName());
                }
                return;
            }
        }
    }

    private void byString(String text, int depth) throws Exception {
        out.printf("%n##### functions using strings containing \"%s\"%n", text);
        DataIterator it = currentProgram.getListing().getDefinedData(true);
        while (it.hasNext() && !monitor.isCancelled()) {
            Data d = it.next();
            if (!d.hasStringValue()) {
                continue;
            }
            String s = StringDataInstance.getStringDataInstance(d).getStringValue();
            if (s == null || !s.contains(text)) {
                continue;
            }
            for (Reference ref : getReferencesTo(d.getAddress())) {
                Function f = getFunctionContaining(ref.getFromAddress());
                out.printf("%n\"%s\" at %s, used at %s%n", s.length() > 80 ? s.substring(0, 80) : s,
                        fa(d.getAddress()), fa(ref.getFromAddress()));
                if (f != null) {
                    trace(f.getEntryPoint(), depth, 0);
                }
            }
        }
    }
}

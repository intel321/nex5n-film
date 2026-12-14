// Post-script: decompile a list of functions, with every call site (through PLT thunks too) and,
// optionally, their callees to a depth.
//
// Arguments: <out file> <target>...      or   serve:<dir>   (see serve() below)
//   <hex>          function at/containing that file address (made as Thumb if none)
//   e:<hex>        an entry point: make a Thumb function exactly there if there is none
//   name:<symbol>  function by name (first match)
//   callees:<n>    from here on, also decompile callees n levels deep (default 0)
//   callers:<0|1>  from here on, list call sites (default 1)
//   dis:<hex>:<hex> plain listing of the instructions in [start, end)
//   mk:<hex>       clear and (re)create a Thumb function starting exactly there, then decompile it
// @category nex5n
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.address.AddressSet;
import ghidra.program.model.lang.Register;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.InstructionIterator;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.Symbol;
import ghidra.program.model.symbol.SymbolIterator;

import java.io.File;
import java.io.FileWriter;
import java.io.PrintWriter;
import java.math.BigInteger;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

public class GrmDump extends GhidraScript {
    private DecompInterface dec;
    private PrintWriter out;
    private long base;
    private int calleeDepth = 0;
    private boolean callers = true;
    private final Set<Address> printed = new HashSet<>();

    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        base = currentProgram.getImageBase().getOffset();
        dec = new DecompInterface();
        dec.openProgram(currentProgram);
        if (args[0].startsWith("serve:")) {
            serve(new File(args[0].substring(6)));
            return;
        }
        batch(args[0], Arrays.asList(args).subList(1, args.length));
    }

    private void batch(String outFile, List<String> targets) throws Exception {
        out = new PrintWriter(new FileWriter(outFile));
        calleeDepth = 0;
        callers = true;
        printed.clear();
        for (String a : targets) {
            try {
                one(a.trim());
            } catch (Exception ex) {
                out.printf("?? %s: %s%n", a, ex);
            }
            out.flush();
        }
        out.close();
    }

    // Serve mode (saves Ghidra's minutes-long start-up per query): poll <dir> for *.req files.
    // Each holds the output file on its first line, then one target per line (or space separated).
    // A processed request is renamed to .done; a file named "quit" ends the loop.
    private void serve(File dir) throws Exception {
        while (!monitor.isCancelled()) {
            if (new File(dir, "quit").exists()) {
                return;
            }
            File[] reqs = dir.listFiles((d, n) -> n.endsWith(".req"));
            if (reqs == null || reqs.length == 0) {
                Thread.sleep(500);
                continue;
            }
            Arrays.sort(reqs);
            for (File r : reqs) {
                List<String> lines = new ArrayList<>();
                for (String l : Files.readAllLines(r.toPath())) {
                    for (String w : l.trim().split("\\s+")) {
                        if (!w.isEmpty()) {
                            lines.add(w);
                        }
                    }
                }
                if (!lines.isEmpty()) {
                    batch(lines.get(0), lines.subList(1, lines.size()));
                }
                r.renameTo(new File(dir, r.getName().replace(".req", ".done")));
            }
        }
    }

    private void one(String a) throws Exception {
        {
            if (a.startsWith("callees:")) {
                calleeDepth = Integer.parseInt(a.substring(8));
            } else if (a.startsWith("callers:")) {
                callers = !a.substring(8).equals("0");
            } else if (a.startsWith("name:")) {
                Function f = byName(a.substring(5));
                if (f == null) {
                    out.printf("?? no function named %s%n", a.substring(5));
                } else {
                    dump(f, calleeDepth, 0);
                }
            } else if (a.startsWith("refs:")) {        // references to any address (data too)
                Address at = addr(a.substring(5));
                out.printf("%n--- references to %s%n", fa(at));
                for (Reference ref : getReferencesTo(at)) {
                    Function c = getFunctionContaining(ref.getFromAddress());
                    out.printf("  <- %s from %s in %s%n", ref.getReferenceType(), fa(ref.getFromAddress()),
                            c == null ? "?" : c.getName() + "@" + fa(c.getEntryPoint()));
                }
            } else if (a.startsWith("dis:")) {
                String[] p = a.split(":");
                listing(addr(p[1]), addr(p[2]));
            } else if (a.startsWith("mk:")) {
                Address at = addr(a.substring(3));
                Function old = getFunctionContaining(at);
                if (old != null && !old.getEntryPoint().equals(at)) {
                    out.printf("(removing %s at %s to make a function at %s)%n", old.getName(),
                            fa(old.getEntryPoint()), fa(at));
                    removeFunction(old);
                }
                Function f = make(at);
                if (f == null) {
                    out.printf("?? could not make a function at %s%n", fa(at));
                } else {
                    dump(f, calleeDepth, 0);
                }
            } else if (a.startsWith("e:")) {         // an entry point: make it if needed
                Address at = addr(a.substring(2));
                Function f = getFunctionAt(at);
                if (f == null) {
                    Function old = getFunctionContaining(at);
                    if (old != null) {
                        out.printf("(removing %s at %s to make a function at %s)%n", old.getName(),
                                fa(old.getEntryPoint()), fa(at));
                        removeFunction(old);
                    }
                    f = make(at);
                }
                if (f == null) {
                    out.printf("?? no function at %s%n", fa(at));
                } else {
                    dump(f, calleeDepth, 0);
                }
            } else {
                Address at = addr(a);
                Function f = getFunctionContaining(at);
                if (f == null) {
                    f = make(at);
                }
                if (f == null) {
                    out.printf("?? no function at %s%n", fa(at));
                } else {
                    dump(f, calleeDepth, 0);
                }
            }
        }
    }

    private Address addr(String hex) {
        return toAddr(Long.parseLong(hex.replace("0x", ""), 16) + base);
    }

    private String fa(Address a) {
        return String.format("0x%x", a.getOffset() - base);
    }

    private Function byName(String n) {
        SymbolIterator it = currentProgram.getSymbolTable().getSymbols(n);
        Function thunkOnly = null;
        while (it.hasNext()) {
            Symbol s = it.next();
            Function f = getFunctionAt(s.getAddress());
            if (f != null) {
                if (!f.isThunk()) {
                    return f;
                }
                thunkOnly = f;
            }
        }
        return thunkOnly;
    }

    private Function make(Address a) {
        try {
            Register t = currentProgram.getRegister("TMode");
            BigInteger tm = t == null ? null : currentProgram.getProgramContext().getValue(t, a, false);
            if (getInstructionAt(a) == null || (t != null && !BigInteger.ONE.equals(tm))) {
                // not Thumb code yet (data, ARM, or the middle of a misread instruction): clear up
                // to the next function or 0x100 bytes, then disassemble it as Thumb
                Address end = a.add(0xff);
                Function next = getFunctionAfter(a);
                if (next != null && next.getEntryPoint().compareTo(end) < 0) {
                    end = next.getEntryPoint().subtract(1);
                }
                Instruction c = getInstructionContaining(a);
                Address from = c != null ? c.getAddress() : a;
                clearListing(from, end);
                if (t != null) {
                    currentProgram.getProgramContext().setValue(t, a, end, BigInteger.ONE);
                }
                disassemble(a);
            }
            return createFunction(a, null);
        } catch (Exception ex) {
            out.printf("?? make %s: %s%n", fa(a), ex);
            return null;
        }
    }

    private void listing(Address s, Address e) {
        out.printf("%n--- listing %s..%s%n", fa(s), fa(e));
        InstructionIterator it = currentProgram.getListing().getInstructions(new AddressSet(s, e.subtract(1)), true);
        while (it.hasNext()) {
            Instruction ins = it.next();
            StringBuilder refs = new StringBuilder();
            for (Reference r : ins.getReferencesFrom()) {
                Function f = getFunctionAt(r.getToAddress());
                Symbol sy = getSymbolAt(r.getToAddress());
                refs.append(" ->").append(fa(r.getToAddress()));
                if (f != null) {
                    refs.append("(").append(f.getName()).append(")");
                } else if (sy != null) {
                    refs.append("(").append(sy.getName()).append(")");
                }
            }
            out.printf("  %s  %s%s%n", fa(ins.getAddress()), ins.toString(), refs);
        }
    }

    private void dump(Function f, int depth, int level) throws Exception {
        String pad = "    ".repeat(level);
        Address e = f.getEntryPoint();
        out.printf("%n%s=== %s at %s%s%n", pad, f.getName(), fa(e), f.isThunk() ? " (thunk)" : "");
        if (!printed.add(e)) {
            out.printf("%s(printed above)%n", pad);
            return;
        }
        DecompileResults r = dec.decompileFunction(f, 120, monitor);
        out.println(r.decompileCompleted() ? r.getDecompiledFunction().getC() : "(decompile failed)");
        if (callers) {
            Set<Address> targets = new HashSet<>();
            targets.add(e);
            Address[] th = f.getFunctionThunkAddresses(true);
            if (th != null) {
                for (Address t : th) {
                    targets.add(t);
                }
            }
            int n = 0;
            for (Address t : targets) {
                for (Reference ref : getReferencesTo(t)) {
                    Address from = ref.getFromAddress();
                    Function c = getFunctionContaining(from);
                    if (c != null && c.isThunk()) {
                        continue;               // a thunk chain: its own callers are listed
                    }
                    out.printf("%s<- %s from %s in %s%s%n", pad, ref.getReferenceType(), fa(from),
                            c == null ? "?" : c.getName(), t.equals(e) ? "" : " (via thunk " + fa(t) + ")");
                    n++;
                }
            }
            out.printf("%s(%d references)%n", pad, n);
        }
        if (depth > 0) {
            for (Function c : f.getCalledFunctions(monitor)) {
                Function real = c.isThunk() ? c.getThunkedFunction(true) : c;
                if (real == null || real.isExternal()) {
                    continue;
                }
                dump(real, depth - 1, level + 1);
            }
        }
    }
}

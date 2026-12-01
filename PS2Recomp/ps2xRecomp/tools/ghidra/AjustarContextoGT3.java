// @category GT3
import ghidra.app.script.GhidraScript;
import ghidra.program.model.mem.MemoryBlock;
import java.math.BigInteger;

public class AjustarContextoGT3 extends GhidraScript {
    @Override
    public void run() throws Exception {
        // Addresses read from this exact PAL v1.00 startup routine:
        // the loop at 0x100018 clears BSS through 0x4b461c;
        // instructions at 0x100034/0x100048/0x10005c establish gp.
        MemoryBlock bss = currentProgram.getMemory().getBlock("gt3_bss");
        if (bss == null && currentProgram.getMemory().getBlock(".bss") == null) {
            bss = currentProgram.getMemory().createInitializedBlock(
                "gt3_bss", toAddr(0x354c00), 0x4b4620 - 0x354c00, (byte)0, monitor, false);
            bss.setRead(true);
            bss.setWrite(true);
            bss.setExecute(false);
        }
        var gp = currentProgram.getRegister("gp");
        if (gp == null) throw new IllegalStateException("Registro gp nao encontrado");
        currentProgram.getProgramContext().setValue(
            gp, toAddr(0x100000), toAddr(0x354b82), BigInteger.valueOf(0x359370));
        println("Contexto PAL v1.00: BSS mapeada e gp=0x359370");
    }
}

"""Recompila a traducao VU0 e religa o PS2Recomp sem reconfigurar o CMake."""

from recompilar_runtime import build, compiler, root, run, words


work = build / "ps2xRecomp"
source = root / "PS2Recomp/ps2xRecomp/src/lib/vu_translation_helpers.cpp"
obj = work / "CMakeFiles/ps2_recomp_lib.dir/src/lib/vu_translation_helpers.cpp.obj"
run([compiler, "-DLIBDWARF_STATIC", "@CMakeFiles/ps2_recomp_lib.dir/includes_CXX.rsp",
     "-msse4.1", "-O3", "-DNDEBUG", "-std=gnu++20", "-o", obj, "-c", source], work)
run([compiler.parent / "ar.exe", "rcs", work / "libps2_recomp_lib.a", obj], work)
link_line = (work / "CMakeFiles/ps2_recomp.dir/link.txt").read_text().splitlines()[-1]
run(words(link_line), work)
print("PS2Recomp atualizado com a correcao da VU0.")

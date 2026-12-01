from pathlib import Path
import os,subprocess,sys
root=Path(__file__).parent
env=os.environ.copy()
env['TEMP']=env['TMP']=str(root/'temporarios')
compiler=root/'ferramentas/w64devkit/bin/g++.exe'
env['PATH']=str(compiler.parent)+os.pathsep+env['PATH']
exe=root/'ferramentas/replay_vu.exe'
cwd=root/'build/ps2xRuntime'
subprocess.run([str(compiler),'-std=c++20','-O1','-msse4.1',
    '@CMakeFiles/ps2_runtime.dir/includes_CXX.rsp',str(root/'replay_vu.cpp'),
    '@CMakeFiles/ps2EntryRunner.dir/linkLibs.rsp','-o',str(exe)],
    cwd=cwd,env=env,check=True,creationflags=subprocess.CREATE_NO_WINDOW)
env['GT3_TEST_VU_TRACE']=str(root/'logs/vu-passos.bin')
subprocess.run([str(exe),str(root/'logs/vu-entrada.0.bin')],cwd=cwd,env=env,
    check=True,timeout=10,creationflags=subprocess.CREATE_NO_WINDOW)

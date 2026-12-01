from pathlib import Path
import os,subprocess
root=Path(__file__).parent
env=os.environ.copy();env['TEMP']=env['TMP']=str(root/'temporarios')
cc=root/'ferramentas/w64devkit/bin/g++.exe'
env['PATH']=str(cc.parent)+os.pathsep+env['PATH']
exe=root/'ferramentas/teste_vif_zero.exe';cwd=root/'build/ps2xRuntime'
cmd=[str(cc),'-std=c++20','-O1','-msse4.1','@CMakeFiles/ps2_runtime.dir/includes_CXX.rsp',
 str(root/'teste_vif_zero.cpp'),'@CMakeFiles/ps2EntryRunner.dir/linkLibs.rsp','-o',str(exe)]
for label,args in [('compilar',cmd),('executar',[str(exe)])]:
 r=subprocess.run(args,cwd=cwd,env=env,capture_output=True,timeout=60,creationflags=subprocess.CREATE_NO_WINDOW)
 (root/f'logs/vif-zero-{label}.txt').write_bytes(r.stdout+r.stderr)
 print(label,r.returncode,(r.stdout+r.stderr).decode(errors='replace'))
 if r.returncode:raise SystemExit(r.returncode)

import os,shlex,subprocess,pathlib
os.chdir('/fullon/build/libraries/chain')
p=pathlib.Path('CMakeFiles/chain_safety_unit_tests.dir')
flags=sum([shlex.split(l.split(' = ',1)[1]) for l in (p/'flags.make').read_text().splitlines() if l.startswith(('CXX_DEFINES = ','CXX_INCLUDES = ','CXX_FLAGS = '))],[])
args=shlex.split((p/'link.txt').read_text())
objs=[]
for f in ['main','private_management']:
 src='/work/tests/'+f+'.cpp'
 obj=src+'.o'
 if f!='main' or not os.path.exists(obj) or os.stat(src).st_mtime>os.stat(obj).st_mtime:
  subprocess.run(['c++','-I/work',*flags,'-O0','-std=gnu++20','-c',src,'-o',obj],check=True)
 objs.append(obj)
subprocess.run(['c++',*objs,'-o','/work/adminreg',*args[args.index('-o')+2:]],check=True)
subprocess.run(['/work/adminreg','--report_level=detailed','--log_level=test_suite'],check=True)

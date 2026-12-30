"""tests in the simulator. tests.py [name...] to run some of them"""
import subprocess,sys,os,time,threading,select,termios,tty,re
os.chdir(os.path.dirname(os.path.abspath(__file__))+'/..'); T=time.time
class Sim:
    def __init__(s,name,img,opts=(),fw='ducklinux'):
        s.flash=f'build/t_{name}.flash'; open(s.flash,'wb').write(img)
        s.p=subprocess.Popen(['build/sim','-p',*sum((['-s',o] for o in opts),[]),f'build/{fw}.bin',s.flash],stderr=subprocess.PIPE); s.err=b''
        s.port=s.p.stderr.readline().split()[1].decode(); threading.Thread(target=s.drain,daemon=True).start(); s.fd=None; s.log=b''
    def drain(s):
        while (d:=s.p.stderr.read1(4096)): s.err+=d
    def open(s): s.fd=os.open(s.port,os.O_RDWR|os.O_NOCTTY); tty.setraw(s.fd); a=termios.tcgetattr(s.fd); a[0]|=termios.IXON; termios.tcsetattr(s.fd,termios.TCSANOW,a)
    def until(s,pat,to):
        if s.fd is None: s.open()
        t=T(); n=len(s.log)
        while T()-t<to:
            if select.select([s.fd],[],[],.1)[0]: s.log+=os.read(s.fd,65536)
            if re.search(pat,s.log[max(0,n-20):]): return True
            if s.p.poll() is not None: return False
        return False
    def chip(s):
        import signal
        n=s.err.count(b'NOW '); s.p.send_signal(signal.SIGUSR1)
        while s.err.count(b'NOW ')==n or not s.err.endswith(b'\n'): time.sleep(.002)
        return float(s.err.rsplit(b'NOW ',1)[1].split()[0])
    def say(s,b): os.write(s.fd,b)
    def end(s): s.p.terminate(); s.p.wait(); time.sleep(.1); m=re.search(rb'(\d+) rules broken',s.err); return int(m[1]) if m else -1
IMG=open('build/linux.img','rb').read(); BLANK=b'\xff'*len(IMG); R={}
def check(name,ok,s,note=''): b=s.end(); R[name]=ok; print(('PASS ' if ok and b==0 else 'FAIL ')+name,note,'| rules broken',b,'' if ok and b==0 else (s.log[-300:],s.err[-400:]),flush=True)
def loader(s,to=70): return subprocess.run([sys.executable,'tools/load.py',s.port,'load-only'],capture_output=True,text=True,timeout=to)
def blank_load_boot():
    s=Sim('load',BLANK); a=s.until(b'no linux on the flash',10); r=loader(s); b='checksum ok' in r.stdout and s.until(b'~ # ',70); s.say(b'uname -m\n'); c=s.until(b'riscv32',20)
    check('load.py and boot',a and b and c,s,r.stdout.strip().split('\n')[-2][-40:] if not r.returncode else r.stderr[-200:])
def noflash(): s=Sim('noflash',BLANK,['noflash']); check('no flash',s.until(b'no answer from the flash',15),s)
def ramdead(): s=Sim('ramdead',IMG,['ramdead']); check('no ram',s.until(b'ram test failed, check',20),s)
def ramslow(): s=Sim('ramslow',IMG,['ramslow']); a=s.until(b'trying 12 MHz',15); b=s.until(b'Linux version',100); check('ram only works at 12 MHz',a and b,s)
def damaged(): i=bytearray(IMG); i[400000]^=1; s=Sim('damaged',bytes(i)); check('1 bit error in the flash',s.until(b'wrong checksum on the flash',15),s)
def noise():
    s=Sim('noise',BLANK,['noise']); s.until(b'no linux',10); r=loader(s,100); check('load.py with serial errors','checksum ok' in r.stdout,s,(r.stdout+r.stderr).strip()[-60:])
def badpage(): s=Sim('badpage',BLANK,['badpage']); s.until(b'no linux',10); r=loader(s); check('load.py with a failed page','checksum ok' in r.stdout,s,(r.stdout+r.stderr).strip()[-60:])
def cut():
    s=Sim('cut',BLANK,['cut=40']); s.until(b'no linux',10)
    p=subprocess.Popen([sys.executable,'tools/load.py',s.port,'load-only'],stdout=subprocess.PIPE,stderr=subprocess.STDOUT); s.p.wait(timeout=40); p.kill(); part=open(s.flash,'rb').read(); n=sum(part[i:i+256]!=b'\xff'*256 for i in range(0,len(IMG),256))
    s2=Sim('cut2',part); check('power loss during load.py',s2.until(b'no linux|wrong checksum',15) and 0<n<len(IMG)//256,s2,f'{n} of {len(IMG)//256} pages were written')
def restart():
    s=Sim('restart',IMG); a=s.until(b'Linux version',40); s.say(b'\x1c'); b=s.until(b'press L for the loader',20) and s.until(b'Linux version',40); check('reboot with ctrl-\\',a and b,s)
def swd(): s=Sim('swd',IMG); r=subprocess.run([sys.executable,'tools/load.py',s.port,'swd'],capture_output=True,text=True,timeout=30); check('swd mode','SWD mode' in r.stdout,s)
def paste(img=None,name='paste'):
    s=Sim(name,img or IMG); a=s.until(b'~ # ',75); time.sleep(.5); x=s.chip(); s.say(b'echo abcdefghijklmnopqrstuvwxyz0123456789 > /tmp/p; wc -c /tmp/p\n'); ok=a and s.until(b'37 /tmp/p',30)
    check('paste 66 characters',ok,s,'%.1f s'%(s.chip()-x))
def bigpaste():
    s=Sim('bigpaste',IMG); a=s.until(b'~ # ',75); time.sleep(.5); x=s.chip()
    s.say(b'cat > /tmp/f <<EOF\n'+b''.join(b'line %02d abcdefghijklmnopqrstuvwxyz 012345\n'%i for i in range(40))+b'EOF\nwc /tmp/f\n')
    ok=a and s.until(rb'40 +160 +1680 /tmp/f',60); check('paste 1.7 KB',ok,s,'%.1f s'%(s.chip()-x))
def garbage():
    import random; s=Sim('garbage',IMG); s.open(); end=T()+20
    while T()<end and b'LOADER' not in s.log: s.say(b'L'); s.until(b'LOADER',.05)
    a=b'LOADER' in s.log; random.seed(5); before=s.err
    for i in range(300): s.say(random.randbytes(1000)); s.until(b'zzzz',.02)
    s.until(b'zzzz',6); s.log=b''; body=b'V'+len(IMG).to_bytes(4,'little'); import zlib
    s.say(b'\xa5\x5a'+body+zlib.crc32(body).to_bytes(4,'little')); ok=s.until(b'%08x'%zlib.crc32(IMG),20)
    check('random data to the loader',a and ok,s)
def typing():
    s=Sim('typing',IMG); a=s.until(b'~ # ',75); time.sleep(.5); t=[]
    for ch in b'uname': x=s.chip(); s.say(bytes([ch])); a&=s.until(bytes([ch]),15); t.append(s.chip()-x)
    x=s.chip(); s.say(b'\n'); a&=s.until(b'~ # ',30); e=s.chip()-x
    check('typing latency',a,s,' '.join('%.2f'%v for v in t)+', then %.2f to run uname'%e)
# the no flash version
def Nf(name,*o): return Sim(name,BLANK,('noflashboard',)+o,'ducklinux-noflash')
def nf_boot():
    s=Nf('nf_boot'); a=s.until(b'LOADER to ram',10); x=s.chip(); r=loader(s,100); y=s.chip(); b='checksum ok' in r.stdout and s.until(b'~ # ',75); z=s.chip(); s.say(b'uname -m\n'); c=s.until(b'riscv32',20)
    s.say(b'\x1c'); d=s.until(b'LOADER to ram',20); check('no flash version: load.py, boot, reboot',a and b and c and d,s,f'{y-x:.0f} s to send, {z-y:.0f} s to boot '+r.stderr[-200:])
def nf_noise(): s=Nf('nf_noise','noise'); r=loader(s,120); check('no flash version: serial errors','checksum ok' in r.stdout and s.until(b'Linux version',60),s,(r.stdout+r.stderr).strip()[-60:])
def nf_ramslow(): s=Nf('nf_ramslow','ramslow'); a=s.until(b'trying 12 MHz',15); r=loader(s,100); check('no flash version: ram only works at 12 MHz',a and s.until(b'Linux version',100),s,r.stderr[-200:])
def nf_ramdead(): s=Nf('nf_ramdead','ramdead'); check('no flash version: no ram',s.until(b'ram test failed, check',20),s)
def nf_swd(): s=Nf('nf_swd'); r=subprocess.run([sys.executable,'tools/load.py',s.port,'swd'],capture_output=True,text=True,timeout=30); check('no flash version: swd mode','SWD mode' in r.stdout,s)
def nf_again():
    s=Nf('nf_again'); s.until(b'LOADER to ram',10); p=subprocess.Popen([sys.executable,'tools/load.py',s.port,'load-only'],stdout=subprocess.PIPE,stderr=subprocess.STDOUT); time.sleep(4); part=p.poll() is None; p.kill()
    r=loader(s,100); check('no flash version: load.py stopped halfway, then again',part and 'checksum ok' in r.stdout and s.until(b'Linux version',60),s,(r.stdout+r.stderr).strip()[-60:])
def nf_empty():
    import zlib; s=Nf('nf_empty'); a=s.until(b'LOADER to ram',10); b=b'G'+bytes(4); s.say(b'\xa5\x5a'+b+zlib.crc32(b).to_bytes(4,'little')); c=s.until(b'no linux in the ram',10); r=loader(s,100)
    check('no flash version: booted with nothing sent, then load.py',a and c and 'checksum ok' in r.stdout,s,(r.stdout+r.stderr).strip()[-60:])
todo=sys.argv[1:] or ['noflash','ramdead','damaged','swd','restart','cut','blank_load_boot','noise','badpage','garbage','ramslow','paste','bigpaste','typing','nf_boot','nf_noise','nf_ramslow','nf_ramdead','nf_swd','nf_again','nf_empty']
th=[threading.Thread(target=globals()[n]) for n in todo]; [t.start() for t in th]; [t.join() for t in th]; print(sum(R.values()),'of',len(todo),'passed')

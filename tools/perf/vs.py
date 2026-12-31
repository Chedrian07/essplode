#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""vs.py [ROUNDS] [MINUTES]: the same Windows, timed in Superfast and in QEMU's translator, the engine UTM uses for x86-64 guests.

Both start the same raw disk (IMG, VARS) in fresh copies with the same firmware, cores (P, default 6), memory (8 GB), SATA disk and
disc and serial port, without a network, and neither opens a window. Nothing is typed and no guest tools are needed: the machine signs in by
itself and has a Run entry `cmd /c if exist d:\\auto.cmd call d:\\auto.cmd`, and the disc's auto.cmd marks the desktop on COM1, waits
SETTLE seconds (default 60) and runs the steps of apps.sh or work.sh. The host times the start; Windows times the steps, and its clock
is checked against the host's. The two take turns in going first. A run that does not finish within MINUTES (default 60) does not count. QEMU gets a copy that has started there before (QIMG), so that Windows does not
look for its drivers during the test: PREP=1 makes it, by letting IMG run in QEMU twice, PREP_MIN minutes (default 25) each.
"""
import json, os, re, shutil, socket, statistics as st, subprocess as sp, sys, threading, time
here = os.path.dirname(os.path.abspath(__file__)); repo = os.path.dirname(os.path.dirname(here)); E = os.environ.get
SF = os.path.abspath(E('SF', os.path.expanduser('~/Library/Caches/superfast-test'))); os.makedirs(SF + '/build/vs', exist_ok=True)
IMG, VARS = E('IMG', SF + '/keep/w11calm.img'), E('VARS', SF + '/keep/w11calm.fd')
QIMG = E('QIMG', IMG[:-4] + '-q.img')
P, SETTLE, CODE = E('P', '6'), int(E('SETTLE', '60')), repo + '/build/edk2-x86_64-code-cumpute.fd'
QCPU = E('QCPU', 'max')

def disc(kind):
    d, iso = f'{SF}/build/vs/{kind}-cd', f'{SF}/build/vs/{kind}.iso'
    shutil.rmtree(d, ignore_errors=True)
    if os.path.exists(iso): os.unlink(iso)
    os.makedirs(d)
    body = ''
    if kind != 'none':
        for f in os.listdir(f'{here}/{kind}-cd'):
            t = open(f'{here}/{kind}-cd/{f}', newline='').read()
            open(f'{d}/{f}', 'w', newline='').write(t.replace('20000', '180000', 1)) # a slow window is a time too, not a failure
        body = f'ping -n {SETTLE + 1} 127.0.0.1 >nul\r\ncall d:\\b.cmd\r\n'
    open(d + '/auto.cmd', 'w', newline='').write('@echo off\r\nmode com1: baud=115200 parity=n data=8 stop=1 to=off xon=off odsr=off octs=off dtr=off rts=off idsr=off >nul\r\npowercfg /x monitor-timeout-ac 0\r\necho @@desktop>\\\\.\\COM1\r\n' + body)
    sp.run(['hdiutil', 'makehybrid', '-quiet', '-iso', '-joliet', '-default-volume-name', 'VS', '-o', iso, d], check=True)
    return iso

# QEMU gets no variables file: this firmware stops at one there, and finds Windows without it.
def command(emu, img, fd, iso, mon):
    if emu == 'superfast':
        return [repo + '/build/superfast', '-a', '-p', P, '-m', '8192', '-f', CODE, '-v', fd, '-d', img, '-c', iso]
    return ['qemu-system-x86_64', '-M', 'q35,smm=off', '-accel', 'tcg,thread=multi,tb-size=2048', '-cpu', QCPU, '-smp', f'{P},sockets=1,cores={P}', '-m', '8192',
            '-drive', f'if=pflash,unit=0,format=raw,readonly=on,file={CODE}',
            '-drive', f'if=none,id=d,format=raw,file={img},cache=writeback,discard=unmap', '-device', 'ide-hd,drive=d,bus=ide.0,bootindex=0',
            '-drive', f'if=none,id=c,format=raw,media=cdrom,readonly=on,file={iso}', '-device', 'ide-cd,drive=c,bus=ide.1',
            '-nic', 'none', '-vga', 'std', '-rtc', 'base=utc', '-global', 'ICH9-LPC.disable_s3=1', '-global', 'ICH9-LPC.disable_s4=1', '-display', 'none', '-serial', 'stdio', '-monitor', f'unix:{mon},server,nowait']

def monitor(mon, *lines):
    s = socket.socket(socket.AF_UNIX); s.settimeout(5); s.connect(mon)
    for l in lines: s.sendall((l + '\n').encode()); time.sleep(.5)
    s.close()

def run(emu, iso, minutes, until, keep=None, src=None):
    """starts a copy; returns the marks as (seconds since the start, text). keep: leave it on so many minutes, shut it down, save it as QIMG"""
    n = f'vs-{emu}'; img, fd, mon = f'{SF}/win/{n}.img', f'{SF}/win/{n}.fd', f'/tmp/{n}.{os.getpid()}'
    def clean():
        for f in (img, fd, mon):
            if os.path.exists(f): os.unlink(f)
    os.makedirs(SF + '/win', exist_ok=True); clean()
    for a, b in zip((src or (QIMG if emu == 'qemu' else IMG), VARS), (img, fd)): sp.run(['cp', '-c', a, b], check=True)
    marks, done, err = [], threading.Event(), open(f'{SF}/build/vs/{n}.log', 'wb')
    t0 = time.monotonic(); p = sp.Popen(command(emu, img, fd, iso, mon), stdin=sp.PIPE, stdout=sp.PIPE, stderr=err, env=dict(os.environ, HDA_MUTE='1'))
    def read():
        buf = b''
        while b := os.read(p.stdout.fileno(), 4096):
            buf += b
            while b'\n' in buf:
                l, buf = buf.split(b'\n', 1)
                if b'@@' in l and l.split(b'@@')[1].strip():
                    m = l.split(b'@@')[1].strip().decode('latin1'); marks.append((time.monotonic() - t0, m)); print(f'  {emu} {marks[-1][0]:8.1f} {m}', flush=True)
                    if m == until: done.set()
        done.set()
    try:
        threading.Thread(target=read, daemon=True).start(); done.wait(minutes * 60)
        if keep:
            if not any(m == until for _, m in marks): sys.exit(f'{emu} never reached the desktop: no copy made')
            time.sleep(keep * 60)
            for _ in range(5): # with the screen asleep, the power button may only wake it
                monitor(mon, 'sendkey shift'); time.sleep(8); monitor(mon, 'system_powerdown')
                try: p.wait(240); break
                except sp.TimeoutExpired: pass
            else: sys.exit('Windows did not shut down: no copy made')
            os.replace(img, QIMG); return marks
        try:
            if emu == 'qemu': monitor(mon, f'screendump {SF}/build/vs/{n}.ppm', 'quit')
            else: p.stdin.write(b'quit\n'); p.stdin.flush()
            p.wait(60)
        except (OSError, sp.TimeoutExpired): pass
        return marks
    finally:
        if p.poll() is None: p.kill(); p.wait()
        clean()

def busy():
    o = sp.run('top -l 2 -s 10 -n 0', shell=True, capture_output=True, text=True).stdout
    a = re.findall(r'CPU usage: ([\d.]+)% user, ([\d.]+)% sys', o)[-1]
    return (float(a[0]) + float(a[1])) * os.cpu_count() / 100

most = 0
def quiet():
    global most
    for _ in range(int(E('WAIT', '60'))):
        b = busy()
        if b < 2 or E('FORCE') == '1': most = max(most, b); return
        print(f'the Mac is busy ({b:.1f} cores), waiting', flush=True); time.sleep(50)
    sys.exit('the Mac stayed busy: no more numbers')

APPS = {'edge': 'Edge', 'firefox': 'Firefox', 'notepad': 'Notepad', 'mspaint': 'Paint', 'explorer': 'File Explorer', 'taskmgr': 'Task Manager'}
WORK = {'launch': 'Start 150 small programs', 'pshell': 'Start PowerShell twice', 'files': 'Write and delete 1,500 files', 'window': 'Open three windows', 'switch': '60,000 thread handovers'}

def main():
    rounds, minutes = int((sys.argv + ['3'])[1]) if len(sys.argv) > 1 else 3, float(sys.argv[2]) if len(sys.argv) > 2 else 60
    emus = E('EMUS', 'superfast qemu').split()
    if E('PREP') == '1' or 'qemu' in emus and not os.path.exists(QIMG):
        for src in (IMG, QIMG): run('qemu', disc('none'), 60, 'desktop', float(E('PREP_MIN', '25')), src)
        print('QEMU copy made', flush=True)
        if E('PREP') == '1': return
    d = {}; isos = {k: disc(k) for k in E('KINDS', 'apps work').split()}
    for r in range(rounds):
        for kind, iso in isos.items():
            for emu in emus if r % 2 == 0 else emus[::-1]:
                quiet(); print(f'round {r + 1} {kind} {emu}', flush=True)
                marks = run(emu, iso, minutes, 'end')
                if not any(m == 'end' for _, m in marks) or sum(m.split()[0] in ('app', 'warm', 'work') for _, m in marks) != {'apps': 12, 'work': 30}[kind]:
                    print(f'{emu} {kind} round {r + 1}: not finished, left out', flush=True); continue
                add = lambda k, s: d.setdefault(k, {}).setdefault(emu, []).append(s); w = {}
                for t, m in marks:
                    a = m.split()
                    if a[0] == 'desktop': add('Windows 11 from power on to the desktop', t)
                    elif a[:2] == ['warm', 'taskmgr']: pass # it runs elevated, so the first one is still open
                    elif a[0] in ('app', 'warm') and len(a) > 3 and a[1] in APPS:
                        if a[3] == '-1': print(f'{emu}: no window: {m}', flush=True)
                        else: add(f"Open {APPS[a[1]]}, {'first time' if a[0] == 'app' else 'again'}", int(a[3]) / 1000)
                    elif a[0] == 'work': w.setdefault(a[1], []).append(int(a[2]) / 1000)
                for k, v in w.items(): add(WORK.get(k, k), st.median(v))
                if kind == 'work': # what the host saw between the marks of one round, against what Windows says; the rest is the echo
                    g = [(t2 - t1, int(m2.split()[2]) / 1000) for (t1, m1), (t2, m2) in zip(marks, marks[1:]) if m1[:4] == m2[:4] == 'work']
                    print(f'{emu} clock: {sum(b for _, b in g):.1f} s in Windows, {sum(a for a, _ in g):.1f} s on the Mac with the marks', flush=True)
                json.dump({'most': most, 'times': d}, open(f'{SF}/build/vs/result.json', 'w'), indent=1)
    out = ['| | ' + ' | '.join('Essplode' if e == 'superfast' else 'QEMU' for e in emus) + (' | times faster |' if len(emus) == 2 else ' |'), '| --- |' + ' ---: |' * (len(emus) + (len(emus) == 2))]
    for k, v in d.items():
        c = [f'{st.median(v[e]):.2f} s ({min(v[e]):.2f}-{max(v[e]):.2f}, {len(v[e])}x)' if e in v else 'not finished' for e in emus]
        if len(emus) == 2: c.append(f'{st.median(v[emus[1]]) / st.median(v[emus[0]]):.1f}' if all(e in v for e in emus) else '-')
        out.append(f'| {k} | ' + ' | '.join(c) + ' |')
    out += ['', f"{sp.getoutput('sysctl -n machdep.cpu.brand_string')}, macOS {sp.getoutput('sw_vers -productVersion')}, Essplode {sp.getoutput(f'git -C {repo} describe --always --dirty')}, "
            f"{sp.getoutput('qemu-system-x86_64 --version').splitlines()[0]} (TCG, one thread a core, -cpu {QCPU}), {time.strftime('%Y-%m-%d')}. {P} cores and 8 GB in both. "
            f"Median (lowest-highest, rounds). Other work on the Mac: at most {most:.1f} cores."]
    open(repo + '/build/vs.md', 'w').write('\n'.join(out) + '\n'); print('\n'.join(out))

if __name__ == '__main__': main()

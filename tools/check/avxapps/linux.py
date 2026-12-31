#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Runs inside Ubuntu or Fedora for avxapps.sh: python3 linux.py SHARE. Programs that choose AVX2 by themselves, each line
# NAME HASH MS [FIELDS], in SHARE/result.txt; the floating-point answers of the C library in SHARE/math.bin.
import array, hashlib, http.server, math, os, random, shutil, subprocess as sp, sys, threading, time
S = sys.argv[1]; T = os.path.expanduser('~/avxapps'); shutil.rmtree(T, 1); os.makedirs(T); os.chdir(T)
lock = threading.Lock(); done = threading.Event()
def say(s):
    with lock, open(S + '/result.txt', 'a') as f: f.write(s + '\n')
    if s.startswith('firefox-end '): done.set()
def run(name, f):
    t = time.time()
    try: r = f()
    except Exception as e: say(name + ' error 0 ' + '_'.join(str(e).split())[:90]); return
    say('%s %s %d' % (name, r, (time.time() - t) * 1000))
def sh(c, data=None, env=None):
    p = sp.run(c, shell=True, input=data, stdout=sp.PIPE, stderr=sp.PIPE, timeout=300, env={**os.environ, 'LC_ALL': 'C', **(env or {})})
    if p.returncode: raise RuntimeError('%d_%s' % (p.returncode, p.stderr.decode(errors='replace').strip()[-60:]))
    return p.stdout
H = lambda b: hashlib.md5(b).hexdigest()[:16]
say('go 0 0')
flags = open('/proc/cpuinfo').read().split()
say('cpu-avx2 %s 0' % ('yes' if 'avx2' in flags and 'fma' in flags else 'no'))
r = random.Random(1); words = [''.join(r.choice('abcdefghijklmnopqrstuvwxyz') for _ in range(r.randint(2, 11))) for _ in range(5000)]
text = ('\n'.join(' '.join(r.choice(words) for _ in range(12)) for _ in range(200000)) + '\n').encode(); noise = random.Random(2).randbytes(32 << 20)
open('text', 'wb').write(text); open('noise', 'wb').write(noise)
say('input %s 0' % H(text + noise))
if shutil.which('openssl'):
    for d in 'md5 sha1 sha256 sha512 sha3-256 blake2b512'.split(): run('openssl-' + d, lambda: H(sh('openssl dgst -%s < noise' % d)))
    for c in 'aes-256-ctr aes-256-cbc chacha20 camellia-256-cbc'.split():
        k = '-K ' + '1f' * 32 + ' -iv ' + '2e' * 16
        run('openssl-' + c, lambda: H(sh('openssl enc -%s %s < noise > e && md5sum < e' % (c, k))) + ('' if sh('openssl enc -d -%s %s < e' % (c, k)) == noise else 'BAD'))
    def pk(a): # signs with one path and checks with the other (AVX2 hidden from OpenSSL)
        sh('openssl genpkey %s -out key && openssl pkey -in key -pubout -out pub && head -c 32 noise > in' % a)
        raw = ' -rawin' if 'ed25519' in a else ''; no = {'OPENSSL_ia32cap': '~0x1000000000000000:~0x20'}
        for i in range(20):
            for x, y in ((None, no), (no, None)):
                sh('openssl pkeyutl -sign -inkey key%s -in in -out sig' % raw, env=x); sh('openssl pkeyutl -verify -pubin -inkey pub%s -in in -sigfile sig' % raw, env=y)
        return 'verified'
    for n, a in (('rsa', '-algorithm RSA -pkeyopt rsa_keygen_bits:2048'), ('p256', '-algorithm EC -pkeyopt ec_paramgen_curve:P-256'), ('ed25519', '-algorithm ed25519')): run('openssl-' + n, lambda: pk(a))
for z, a in (('gzip', '-n -6'), ('bzip2', '-6'), ('xz', '-2 -T1'), ('zstd', '-9 -T1')):
    if shutil.which(z): run(z, lambda: H(sh('%s %s -c text | tee z | %s -dc | cmp - text && cat z' % (z, a, z))))
for n, c in (('sort', 'sort text'), ('sort-n', 'tr " " "\\n" < text | sort | uniq -c | sort -rn'), ('grep', 'grep -c "ab.*yz" text; grep -F -c -e "%s" text' % words[7]), ('wc', 'wc text'), ('sed', 'sed "s/a[b-f]/<&>/g" text'),
             ('awk', "awk '{for(i=1;i<=NF;i++)n[length($i)]+=i*1.37;} END{for(i=1;i<20;i++)printf \"%.6f \", n[i]}' text"), ('base64', 'base64 < noise | base64 -d | cmp - noise && base64 noise'), ('cksum', 'cksum < noise; cksum -a crc32b < noise')): run(n, lambda: H(sh(c)))
def libc():
    r = random.Random(3); o = array.array('d')
    for f in (math.sin, math.cos, math.tan, math.atan, math.exp, math.log, math.log2): o.extend(f(r.uniform(.001, 40)) for _ in range(40000))
    for f in (math.pow, math.atan2): o.extend(f(r.uniform(.001, 40), r.uniform(-9, 9)) for _ in range(40000))
    open(S + '/math.bin', 'wb').write(o.tobytes()); return 'values'
run('libc-math', libc)
if shutil.which('ffmpeg'): run('ffmpeg', lambda: H(sh('ffmpeg -v error -i %s/av1.webm -f framemd5 -' % S)))
if shutil.which('gst-launch-1.0'):
    for f in 'vp9 av1'.split(): run('gst-' + f, lambda: H(sh('gst-launch-1.0 -q filesrc location=%s/%s.webm ! matroskademux ! decodebin ! videoconvert ! video/x-raw,format=I420 ! fdsink fd=1' % (S, f))))
class Q(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a): super().__init__(*a, directory=S)
    def log_message(self, *a): pass
    def do_POST(self): say(self.rfile.read(int(self.headers['Content-Length'])).decode()); self.send_response(200); self.send_header('Content-Length', '0'); self.end_headers()
if shutil.which('firefox'):
    s = http.server.ThreadingHTTPServer(('127.0.0.1', 8099), Q); threading.Thread(target=s.serve_forever, daemon=True).start()
    n = os.path.expanduser('~/snap/firefox/common') # a snap may write there
    P = (n if os.path.isdir('/snap/firefox') else T) + '/avxapps-profile'; shutil.rmtree(P, 1); os.makedirs(P); shutil.copy(S + '/user.js', P)
    b = sp.Popen(['firefox', '--new-instance', '--profile', P, 'http://127.0.0.1:8099/page.html?who=firefox'], stdout=sp.DEVNULL, stderr=sp.DEVNULL)
    t = time.time()
    while not done.wait(2) and time.time() - t < 900:
        if b.poll() is not None and time.time() - t > 60: say('firefox-quit error 0 %s' % b.returncode); break
    if not done.is_set(): say('firefox-timeout error 0 0')
c = sp.run('coredumpctl --no-legend --no-pager list 2>/dev/null; journalctl -b --no-pager -k 2>/dev/null | grep -E "invalid opcode|segfault|trap "', shell=True, stdout=sp.PIPE).stdout.decode()
for l in c.splitlines()[:20]: say('crash ' + l.strip().replace(' ', '_')[:180] + ' 0')
say('all-done 0 0')

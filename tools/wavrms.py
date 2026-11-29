import wave, sys, struct, math
for p in sys.argv[1:]:
    w = wave.open(p); n = w.getnframes(); r = w.getframerate(); ch = w.getnchannels(); d = w.readframes(n)
    s = struct.unpack('<%dh' % (len(d)//2), d)
    per = r*ch
    rms = [int(math.sqrt(sum(x*x for x in s[i:i+per:7])/max(1,len(s[i:i+per:7])))) for i in range(0, len(s), per)]
    # count zero-runs > 20 ms in the middle (gaps)
    print(p.split('/')[-1], r, ch, round(n/r,1), 's rms/s:', rms[:45])

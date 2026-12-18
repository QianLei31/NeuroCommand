"""Loopback fixture transport only: no detector, board, remote access or disk spool."""
import argparse
import hashlib
import json
import socket
import sys
import time
from pathlib import Path

p=argparse.ArgumentParser()
p.add_argument("fixture_dir",type=Path)
p.add_argument("case")
a=p.parse_args()
sys.path.insert(0,str(a.fixture_dir.resolve()))
from fixture import chunks as fixture_chunks
if a.case=="historic":
    from historic_positive import chunks
    stream=chunks();fs=61258.5;total=305890
else:
    import zipfile
    with zipfile.ZipFile(a.fixture_dir/"fixtures.zip") as z:
        meta=json.loads(z.read("manifest.json"))
    fs=1e9/28/480
    total={"native":65536,"weak":458752,"rotate":458752,"repeat_clean":458752,
           "drift":meta["source_frames"]//4*4}[a.case]
    stream=fixture_chunks(a.case)
with socket.socket() as ctrl,socket.socket() as data:
    for s in (ctrl,data):s.bind(("127.0.0.1",0));s.listen(1);s.settimeout(15)
    print(json.dumps(dict(control=ctrl.getsockname()[1],data=data.getsockname()[1],
                          frames=total,fs=fs)),flush=True)
    c,_=ctrl.accept()
    with c:
        command=b""
        while len(command)<4:command+=c.recv(4-len(command))
        assert command==b"ctre"
        d,_=data.accept()
        with d:
            assert sys.stdin.readline().strip()=="go"
            h=hashlib.sha256();sent=0;start=time.monotonic()
            for block in stream:
                h.update(block);d.sendall(block[:513]);d.sendall(block[513:])
                sent+=len(block)//512
                delay=start+sent/fs-time.monotonic()
                if delay>0:time.sleep(delay)
            assert sent==total
            print(json.dumps(dict(frames=sent,sha256=h.hexdigest())),flush=True)
            c.settimeout(60);c.recv(32)

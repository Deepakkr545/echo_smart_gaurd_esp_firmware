#!/usr/bin/env python3
"""ESG 1.2.0 factory provisioning, offline bundle creation and local UART install.
No firmware compilation, flash, cloud calls, secret logging or automatic package install.
"""
import argparse, csv, datetime, hashlib, json, os, pathlib, re, secrets, struct, sys, time, zlib
P=pathlib.Path
MAX=6144

def require(ok,message):
    if not ok: raise ValueError(message)

def chip(value):
    s=str(value).lower(); require(re.fullmatch(r'[0-9a-f]{6}',s) is not None,'Chip ID must be six hex digits (include leading zeros).'); return s

def private_output(path):
    p=P(path).expanduser().resolve()
    # Reject repositories and the workspace; use a protected local factory directory.
    require(not any((a/'.git').exists() or (a/'ESP_Android_Application').is_dir() or (a/'ESP_Module_Firmware').is_dir() for a in [p,*p.parents]),'Private factory output must be outside the project/Git workspace.')
    require(not p.exists(),'Output directory already exists. Refusing to overwrite factory credentials.');return p

def secure_write(path,data):
    fd=os.open(path,os.O_WRONLY|os.O_CREAT|os.O_EXCL,0o600)
    with os.fdopen(fd,'wb') as f:f.write(data)

def decode(raw):
    require(50<=len(raw)<=MAX and raw[:4]==b'ESP2' and zlib.crc32(raw[:-4])==struct.unpack_from('<I',raw,len(raw)-4)[0],'Invalid provisioning record/CRC')
    role,n,uid,identity,cl,kl=struct.unpack_from('<BBI32sHH',raw,4)
    require(role in (1,2) and 0<=n<=5 and uid<=0xffffff and any(identity) and 128<=cl<=1536 and 128<=kl<=2048,'Invalid bundle header')
    end=len(raw)-4;pos=46
    def take(n):
        nonlocal pos
        require(n<=end-pos,'Truncated provisioning record');v=raw[pos:pos+n];pos+=n;return v
    cert,key=take(cl),take(kl);peers=[]
    for _ in range(n):
        secret=take(32);length=struct.unpack('<H',take(2))[0]
        require(any(secret) and secret!=identity and all(secret!=p[0] for p in peers),'Duplicate/invalid peer key')
        require((role==1 and 128<=length<=512) or (role==2 and length==0),'Wrong peer public-key shape')
        peers.append((secret,take(length)))
    require(pos==end,'Trailing data');return role,f'{uid:06x}',identity,cert,key,peers

def create(inventory,out):
    try:
        from cryptography import x509
        from cryptography.hazmat.primitives import hashes,serialization
        from cryptography.hazmat.primitives.asymmetric import rsa
        from cryptography.x509.oid import NameOID
    except ImportError: raise ValueError('Install Python cryptography in your existing environment before factory generation (pip install cryptography).')
    inv=json.loads(P(inventory).read_text(encoding='utf-8-sig'));out=private_output(out)
    units=inv.get('devices');links=inv.get('links');require(isinstance(units,list) and 1<=len(units)<=1000 and isinstance(links,list),'Inventory requires devices and links lists (1–1000 units per batch).')
    devices={}
    for d in units:
        require(isinstance(d,dict) and set(d)=={'role','chip'},'Each device requires role and chip only.')
        c=chip(d['chip']);r=d['role'];require(r in ('sensor','buzzer') and c not in devices,'Duplicate chip ID or invalid role')
        devices[c]={'role':r,'links':[]}
    pairs=set()
    for link in links:
        require(isinstance(link,dict) and set(link)=={'sensor','buzzer'},'Link must specify sensor and buzzer chip IDs.')
        s,b=chip(link['sensor']),chip(link['buzzer']);require(s in devices and b in devices and devices[s]['role']=='sensor' and devices[b]['role']=='buzzer' and (s,b) not in pairs,'Invalid or duplicate peer link');pairs.add((s,b))
        k=secrets.token_bytes(32);devices[s]['links'].append((b,k));devices[b]['links'].append((s,k))
    require(all(len(d['links'])<=5 for d in devices.values()),'Maximum five distinct peers per device.')
    out.mkdir(parents=True,mode=0o700)
    # No private PEM copies are created. Only the private device record is stored.
    now=datetime.datetime.now(datetime.timezone.utc)
    for c,d in devices.items():
        k=rsa.generate_private_key(public_exponent=65537,key_size=2048)
        name=x509.Name([x509.NameAttribute(NameOID.COMMON_NAME,'ESG-'+d['role']+'-'+c)])
        cert=(x509.CertificateBuilder().subject_name(name).issuer_name(name).public_key(k.public_key()).serial_number(x509.random_serial_number()).not_valid_before(now-datetime.timedelta(days=1)).not_valid_after(now+datetime.timedelta(days=3650)).add_extension(x509.BasicConstraints(ca=False,path_length=None),critical=True).add_extension(x509.ExtendedKeyUsage([x509.oid.ExtendedKeyUsageOID.SERVER_AUTH]),critical=False).sign(k,hashes.SHA256()))
        d['identity']=secrets.token_bytes(32);d['cert']=cert.public_bytes(serialization.Encoding.DER);d['key']=k.private_bytes(serialization.Encoding.DER,serialization.PrivateFormat.TraditionalOpenSSL,serialization.NoEncryption());d['public']=k.public_key().public_bytes(serialization.Encoding.DER,serialization.PublicFormat.SubjectPublicKeyInfo)
        require(cert.public_key().public_numbers()==k.public_key().public_numbers(),'Certificate/key mismatch')
    labels=[]
    for c,d in devices.items():
        role=1 if d['role']=='sensor' else 2;peers=sorted(d['links'],key=lambda x:x[0]);cert,key=d['cert'],d['key']
        raw=b'ESP2'+struct.pack('<BBI32sHH',role,len(peers),int(c,16),d['identity'],len(cert),len(key))+cert+key
        for target,secret in peers:
            public=devices[target]['public'] if role==1 else b''
            raw+=secret+struct.pack('<H',len(public))+public
        raw+=struct.pack('<I',zlib.crc32(raw));decode(raw)
        filename=d['role']+'-'+c+'.esgp';secure_write(out/filename,raw)
        labels.append({'role':d['role'],'chip':c,'certificate_sha256':hashlib.sha256(cert).hexdigest(),'bundle':filename,'peers':';'.join(f'{"192.0.2."+str(i+1) if role==1 else "peer-"+str(i+1)}={t}' for i,(t,_) in enumerate(peers))})
    with (out/'PUBLIC_FACTORY_LABELS.csv').open('x',newline='',encoding='utf-8') as f:
        w=csv.DictWriter(f,fieldnames=list(labels[0]));w.writeheader();w.writerows(labels)
    print(f'Created {len(labels)} distinct private provisioning bundles. Print SHA-256 labels from PUBLIC_FACTORY_LABELS.csv; keep .esgp files private. No device flashed.')

def serial_port(port):
    try: import serial
    except ImportError: raise ValueError('Python pyserial required for USB provisioning (pip install pyserial).')
    # Do not deliberately toggle bootloader lines. Board wiring may still reset on open.
    s=serial.Serial();s.port=port;s.baudrate=115200;s.timeout=0.3;s.write_timeout=5;s.dtr=False;s.rts=False;s.open();return s

def send(s,line):s.write((line+'\n').encode('ascii'));s.flush()
def wait(s,match,timeout=15):
    end=time.monotonic()+timeout
    while time.monotonic()<end:
        line=s.readline().decode('ascii',errors='ignore').strip()
        if line.startswith('ESG_FACTORY_REJECT '):raise ValueError('Device rejected factory action: '+line.split(' ')[1]+' '+line.split(' ')[-1])
        if match(line):return line
    raise ValueError('No confirmed response. Do not replay a commit; query status and inspect the physical unit.')
def status(s):
    for _ in range(4):
        send(s,'ESG_FACTORY_STATUS')
        try:return wait(s,lambda x:re.fullmatch(r'ESG_FACTORY_STATUS (sensor|buzzer) [0-9a-f]{6} (READY|UNMOUNTED|MISSING|INVALID) (-|[0-9a-f]{64})',x),4).split()
        except ValueError:pass
    raise ValueError('Factory status not available. Close serial monitor and check USB/firmware.')

def install(port,bundle,format_fresh):
    raw=P(bundle).read_bytes();role,c,_,cert,_,_=decode(raw);name='sensor' if role==1 else 'buzzer';fingerprint=hashlib.sha256(cert).hexdigest()
    with serial_port(port) as s:
        time.sleep(2);r=status(s);require(r[1:3]==[name,c],'Wrong physical device/role; no write performed.')
        if r[3]=='READY':require(r[4]==fingerprint,'Different identity already provisioned; no overwrite.');print('Already installed; public fingerprint matches.');return
        if r[3]=='UNMOUNTED':
            require(format_fresh,'Filesystem not mountable. For a confirmed NEW blank device only, use --format-fresh. Never use on an existing unit with data.')
            send(s,f'ESG_FACTORY_FORMAT {name} {c} ERASE_FRESH_FS');wait(s,lambda x:x=='ESG_FACTORY_OK FORMAT',45)
        else:require(r[3]=='MISSING','Existing corrupt provisioning record. Physical recovery required; no overwrite.')
        send(s,'ESG_FACTORY_BEGIN '+str(len(raw)));wait(s,lambda x:x=='ESG_FACTORY_OK BEGIN')
        for i in range(0,len(raw),96):
            send(s,'ESG_FACTORY_DATA '+raw[i:i+96].hex());wait(s,lambda x:x=='ESG_FACTORY_OK DATA')
        send(s,'ESG_FACTORY_COMMIT');wait(s,lambda x:x=='ESG_FACTORY_OK COMMIT',30)
        time.sleep(3);r=status(s);require(r[1:]==[name,c,'READY',fingerprint],'Post-reboot fingerprint not confirmed; inspect physical device.')
    print('Provisioning committed and post-reboot public fingerprint verified. Configure Wi-Fi using ESG app and trusted label.')

def main():
    p=argparse.ArgumentParser(description=__doc__);s=p.add_subparsers(dest='action',required=True)
    c=s.add_parser('create');c.add_argument('--inventory',required=True);c.add_argument('--out',required=True)
    q=s.add_parser('status');q.add_argument('--port',required=True)
    i=s.add_parser('install');i.add_argument('--port',required=True);i.add_argument('--bundle',required=True);i.add_argument('--format-fresh',action='store_true',help='Explicitly allow erasing an unmountable filesystem on a NEW blank device only; firmware checks EEPROM blank.')
    a=p.parse_args()
    if a.action=='create':create(a.inventory,a.out)
    elif a.action=='status':
        with serial_port(a.port) as port:time.sleep(2);print(' '.join(status(port)))
    else:install(a.port,a.bundle,a.format_fresh)
if __name__=='__main__':
    try:main()
    except Exception as e:print('[FAILED] '+str(e),file=sys.stderr);sys.exit(1)

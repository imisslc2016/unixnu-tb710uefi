"""Reconstruct only address properties. No original Android or Apple tree is redistributed."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import tomllib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import tb710fu_memory as m

def be(*words):
    return struct.pack('>'+str(len(words))+'I',*words)
def pairs(items):
    return b''.join(struct.pack('>QQ',a,b) for a,b in items)
def padded(b):
    return b+bytes(-len(b)%4)
def fdt(ddr, memory, fixed, memreserve=(), *, regs=None, cells=2, ranges=b'', ddr_node=True):
    strings = bytearray()
    def node(name, properties, children=()):
        buf = be(1)+padded(name.encode()+b'\0')
        for key,data in properties:
            buf += be(3,len(data),len(strings))+padded(data)
            strings.extend(key.encode()+b'\0')
        return buf+b''.join(children)+be(2)
    props=[('#address-cells',be(cells)),('#size-cells',be(2))]
    ram=node('memory',[('device_type',b'memory\0'),('reg',pairs(memory) if regs is None else regs)])
    banks=node('ddr-regions',[(f'region{i}',pairs([v])+be(0,0)) for i,v in enumerate(ddr)])
    children=[node('fixed@%x'%i,[('reg',pairs([v])),('no-map',b'')]) for i,v in enumerate(fixed)]
    children.append(node('cma',[('size',pairs([(0,0x4000000)])[8:]),('reusable',b'')]))
    reserved=node('reserved-memory',props+[('ranges',ranges)],children)
    tree=node('',props,[ram,reserved]+([banks] if ddr_node else []))+be(9)
    table=pairs(memreserve)+bytes(16)
    offset=40+len(table)
    total=offset+len(tree)+len(strings)
    return be(0xd00dfeed,total,offset,offset+len(tree),40,17,16,0,len(strings),len(tree))+table+tree+strings

def synthetic_tree(gib):
    def node(name,props,children=()):
        props={'name':name.encode()+b'\0',**props}
        return (struct.pack('<II',len(props),len(children))+
                b''.join(struct.pack('<32sI',k.encode(),len(v))+padded(v) for k,v in props.items())+
                b''.join(children))
    n=lambda v:struct.pack('<Q',v)
    p={m.BASE:n(m.HIGH),m.SIZE:n(m.TOP[gib]-m.HIGH),m.WINDOW:n(m.TOP[gib]-m.HIGH),
       m.EXCLUDED:bytes(1024),m.OUTSIDE:bytes(1024),m.KEPT:m.GUARDS[:32]}
    return node('device-tree',{},[node('chosen',p),node('cpus',{'untouched':b'fixture-only'})])

def scenario(gib, captured=None):
    if captured is not None:
        def collect(rows):
            return [(int(p['start'],16),p['bytes']) for p in rows]
        return (collect(captured['ddr'].values()),collect(captured['ram']['/memory']),
                collect(p for v in captured['reserved_fixed'].values() for p in v['ranges']))
    # TB710FU docs/MEMORY_MAP_8GB.md, merged System RAM runs. A 12 GiB
    # reference is also available when running outside the private workspace.
    banks=[(0x80000000,0x80000000),(m.HIGH,(gib-2)<<30)]
    lo=[(0x816e0000,0x81a00000),(0x81cf5000,0x81d00000),(0x81f20000,0x824a0000),
        (0x82800000,0x84800000),(0x84a00000,0x9b000000),(0xa1f80000,0xd4e23000),
        (0xd5100000,0xd8000000),(0xd8800000,0xd8800000),(0xe1bb0000,0xff800000),
        (0xffe00000,0x100000000)]
    hi=[(m.HIGH,0x8afb00000 if gib==8 else 0x8af900000),
        (0x8b0000000,0x8b9f00000 if gib==8 else 0x8b7f00000),
        (0x8c0000000,m.HIGH+((gib-2)<<30))]
    return banks,[(a,b-a) for a,b in lo+hi],[(0xac300000,0x100000),(0xd5100000,0x2b00000)]

def run(work,exe,env,gib,captured=None,adt=None,config=None):
    ddr,ram,fixed=scenario(gib,captured)
    if adt is None:
        adt=synthetic_tree(gib)
        config=b'[boot]\ndefault="xnu"\n[[entry]]\nid="xnu"\ntype="xnu"\nargs="log-reserve=512 data-persist=2"\n'
    tree,cfg,meta=m.prepare_pair(adt,config,gib)
    assert m.prepare_pair(tree,cfg,gib)[:2]==(tree,cfg)
    args=tomllib.loads(cfg.decode())['entry'][0]['args']
    (work/'input.adt').write_bytes(tree)
    (work/'args.txt').write_bytes(args.encode())
    result={'ram_gib':gib,'args':meta['arguments'],'accepted':{},'refused':[]}
    def check(name,data,ok):
        (work/'case.dtb').write_bytes(data)
        cmd=[exe,str(gib),str(int(ok)),'case.dtb','input.adt','args.txt']
        p=subprocess.run(cmd,env=env,cwd=work,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
        if p.returncode:
            raise ValueError(f'{name} {p.returncode}: '+p.stderr.decode(errors='replace')[:1800])
        r=json.loads(p.stdout)
        if ok:
            result['accepted'][name]=r
            first,last=r['ebs']
            assert first['low']-last['low']==0x1000000
            assert first['high']==last['high']
            return r
        assert r=={'refused':True}
        result['refused'].append(name)
    raw=fdt(ddr,ram,fixed)
    normal=check('baseline',raw,True)
    expected={12:10299097088,8:(763+159+5120)*1048576-0x1004000}
    assert normal['ebs'][0]['high']==expected[gib],normal
    changed=check('new-fixed-and-memreserve',fdt(ddr,ram,fixed+[(0xb2000001,0x7fff),(0x8d2000001,0x7fff)],
                                                 [(0xbb000001,0x1fff)]),True)
    for start,end in changed['ranges']:
        for a,b in ((0xb2000000,0xb2008000),(0x8d2000000,0x8d2008000),(0xbb000000,0xbb004000)):
            assert end<=a or start>=b
    assert normal['ebs'][0]['high']-changed['ebs'][0]['high']==32768
    shorter=check('lower-physical-bound',fdt(ddr,ram,fixed+[(m.TOP[gib]-(64<<20)+1,0x20000000)]),True)
    assert shorter['ranges'][-1][1]==m.TOP[gib]-(64<<20)
    assert normal['ebs'][0]['high']-shorter['ebs'][0]['high']==64<<20
    tail=check('isolated-top-fragment',fdt(ddr,ram,fixed+[(m.TOP[gib]-(64<<20),63<<20),
                      (m.TOP[gib]-(1<<18),1<<18)]),True)
    assert tail['ranges']==shorter['ranges']
    fragmented=check('low-table-limit',fdt(ddr,ram,fixed+[
        (0xb8000000+i*0x400000,1) for i in range(24)]),True)
    assert all(item['runs']==16 for item in fragmented['ebs'])
    missing=[]
    for a,n in ram:
        if a<=0x8e0000000<a+n:
            missing.extend([(a,0x8e0000000-a),(0x8e0400000,a+n-0x8e0400000)])
        else:
            missing.append((a,n))
    split=check('split-HLOS',fdt(ddr,list(reversed(missing)),fixed),True)
    assert normal['ebs'][0]['high']-split['ebs'][0]['high']==4<<20
    for name,data in {
        'bad-magic':bytes(4)+raw[4:],
        'truncated':raw[:-9],
        'bad-cells':fdt(ddr,ram,fixed,cells=1),
        'bad-reg-size':fdt(ddr,ram,fixed,regs=pairs(ram)+b'x'),
        'bad-address-translation':fdt(ddr,ram,fixed,ranges=be(0,0)),
        'no-ddr':fdt(ddr,ram,fixed,ddr_node=False),
        'overlap-ddr':fdt(ddr+[ddr[0]],ram,fixed),
        'missing-ram':fdt(ddr,[(0x88000000,0x10000)],fixed),
        'fake-aperture':fdt(ddr,ram+[(0x200000000,0x10000)],fixed),
        'reg-overflow':fdt(ddr,ram+[(2**64-1,1)],fixed),
        'reserved-overflow':fdt(ddr,ram,fixed+[(2**64-1,2)]),
        'memreserve-overflow':fdt(ddr,ram,fixed,[(2**64-1,8)]),
        'bank-head-reserved':fdt(ddr,ram,fixed+[(m.HIGH,0x4000)]),
        'too-many-splits':fdt(ddr,ram,fixed+[(0x8d0000000+i*0x10000,1) for i in range(110)])
    }.items():
        check(name,data,False)
    for bad in [lambda:m.memory_tree(adt,20-gib),
                lambda:m.memory_config(cfg.replace(b'outside-bs=0',b'outside-bs=1')),
                lambda:m.memory_config(cfg.replace(b'outside-bs=0',b'outside-bs=0 data-reset=1')),
                lambda:m.memory_tree(tree[:-1],gib)]:
        try:
            bad()
        except ValueError:
            pass
        else:
            raise AssertionError('unexpected preparation success')
    return result

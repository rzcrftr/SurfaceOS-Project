"""Read the one-time cached sample. Never sends a driver request."""
import json, plistlib, struct, subprocess, sys

def decode(b):
    if len(b)!=336:
        raise ValueError('unknown DPM sample length')
    family,rev,flags=struct.unpack_from('<3I',b)
    if family!=0x8e or not 0x91<=rev<0xff:
        raise ValueError('unexpected PowerPlay family')
    counts=struct.unpack_from('4B',b,332)
    out=dict(family=hex(family),revision=hex(rev),flags=hex(flags),tables={})
    offset=12
    for name,n,limit in zip(('DCFCLK','SOCCLK','FCLK','MEMCLK'),counts,(8,8,4,4)):
        rows=[struct.unpack_from('<II',b,offset+i*8) for i in range(limit)]
        out['tables'][name]=dict(count=n,entries_MHz_quarter_mV=rows)
        offset+=limit*8
    out['counts_differ']=counts[0]!=counts[1]
    return out

def display(b):
    if len(b)!=232: raise ValueError('unexpected display policy size')
    version,routes,sequence,lost=struct.unpack_from('<4I',b)
    if version!=1: raise ValueError('unexpected display policy version')
    out=dict(routes=routes,sequence=sequence,lost=lost)
    for i,key in enumerate(('provider','upload','dcf_request','fabric_request','deep_dcf_request','dal_watermarks')):
        out[key]=dict(zip(('calls','failures','raw_request','result','sequence'),
                          struct.unpack_from('<5I',b,16+20*i)))
    for offset,key in ((136,'reader_ranges'),(180,'writer_ranges')):
        count=struct.unpack_from('<I',b,offset)[0]
        if count>4: raise ValueError('unrecognized watermark count')
        out[key]=[struct.unpack_from('<4H2B',b,offset+4+10*i) for i in range(count)]
    out['nested_uploads'],out['accepted']=struct.unpack_from('<2I',b,224)
    return out

def native_clocks(data):
    if len(data) not in (48,84): raise ValueError('unexpected native clock sample size')
    fields='version routes lost queries invalid display_calls display_status displays paired gfx_raw fabric_raw display_sequence'
    out=dict(zip(fields.split(),struct.unpack_from('<12I',data)))
    if len(data)!={1:48,2:84}.get(out['version']): raise ValueError('unexpected native clock sample version')
    out['valid_queries']=out['queries']-out['invalid']
    if out['version']==2:
        for field,offset in [('settings_gfx',48),('settings_fabric',60)]:
            calls,invalid,raw=struct.unpack_from('<3I',data,offset)
            out[field]=dict(calls=calls,invalid=invalid,last_raw=raw or None)
        out.update(zip(('unbound_levels','unbound_displays','unbound_settings'),struct.unpack_from('<3I',data,72)))
    return out

if __name__=='__main__':
    root=plistlib.loads(subprocess.check_output(['ioreg','-a','-d','1','-l']))
    if isinstance(root,list): root=root[0]
    data=root.get('SurfaceRenoirDpmTable1')
    if data is None:
        sys.exit('No native DPM sample on this boot. Applicability unknown.')
    result=decode(data)
    if 'SurfaceRenoirDisplayPolicy' in root:
        result['display']=display(root['SurfaceRenoirDisplayPolicy'])
    if 'SurfaceRenoirNativeClocks' in root:
        result['native_clocks']=native_clocks(root['SurfaceRenoirNativeClocks'])
    print(json.dumps(result,indent=2))

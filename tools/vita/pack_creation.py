"""Bake MHGU creation meshes for the native GXM player pass.

Run with updated/romfs/nativeNX/arc/player/com and a new output ZIP.
Keep position in SNORM units. The game's per-frame palette supplies scale.
"""
import argparse
import hashlib
import math
from pathlib import Path
import struct as st
import sys
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "mhxx"))
from arc import Arc
import native_tex_gxm as tex
from vertex_layout import lookup_layout, read_uv0

# (stride, weights, UV0). Bridge-only records have no base-map UV.
LAYOUTS = {0xA8FAB018:(20,1,16), 0xD877801B:(32,1,16),
           0xC31F201D:(24,2,16), 0x14D40022:(28,4,20),
           0xBB424027:(36,8,24)}
BRIDGES = {0xB0983013,0xDB7DA014,0x0CB68015,0xA320C016}

def require(ok, what):
    if not ok:
        raise ValueError(what)

def vertex(data, fvf, bones):
    stride, weight_count, uv_at = LAYOUTS[fvf]
    require(len(data)==stride,"truncated vertex")
    pos = [x / 32767.0 for x in st.unpack_from("<3h",data)]
    norm = [x / 127.0 for x in st.unpack_from("<3b",data,8)]
    if weight_count==1:
        uv = read_uv0(data,0,lookup_layout(fvf,stride))
        ids = [data[6],0,0,0]
        weights = [1,0,0,0]
    else:
        uv = st.unpack_from("<2e",data,uv_at)
        w0 = st.unpack_from("<H",data,6)[0]/32767.0
        if weight_count==2:
            a,b = st.unpack_from("<2e",data,20)
            ids = [a,b,0,0]
            weights = [w0,1-w0,0,0]
        elif weight_count==8:
            # The preview shader has four influences. Keep the strongest
            # weights and normalize again after trimming the hair strand.
            weights = [w0] + [x/255.0 for x in data[12:16]]
            weights += list(st.unpack_from("<2e",data,28))
            weights.append(max(0,1-sum(weights)))
            require(0.97<=sum(weights)<=1.03,("hair weights",weights))
            pairs = sorted(zip(weights,data[16:24]),reverse=True)[:4]
            weights, ids = zip(*pairs)
        else:
            ids = list(data[16:20])
            a,b = st.unpack_from("<2e",data,24)
            weights = [w0,a,b,1-w0-a-b]
    require(all(math.isfinite(t) for t in uv) and all(-0.002<=t<=1.002 for t in weights),
            "invalid UV or skin weights")
    weights = [max(x,0) for x in weights]
    total = sum(weights)
    rows = [3*i if w else 0 for i,w in zip(ids,weights)]
    require(all(0<=i<3*bones and int(i)==i for i in rows),("joint index",ids,bones,weights))
    return st.pack("<16f",*pos,*uv,*norm,*rows,*(w/total for w in weights))

def triangles(raw, base, count):
    out, strip = [], []
    for (v,) in st.iter_unpack("<H",raw):
        if v==65535:
            strip.clear()
            continue
        v -= base
        require(0<=v<count,"strip index outside primitive")
        strip.append(v)
        if len(strip)>=3:
            a,b,c = strip[-3:]
            if a!=b and a!=c and b!=c:
                out.extend((a,b,c) if len(strip)%2 else (b,a,c))
    return st.pack("<%dH"%len(out),*out)

def build(root):
    rows = []
    blob = bytearray()
    def append(data):
        blob.extend(bytes(-len(blob)%64))
        off = len(blob)
        blob.extend(data)
        return off

    files = sorted([*root.glob("[mf]/*.arc"),*root.glob("[mf]/060/*.arc"),
                    *root.glob("[mf]/663/*.arc")])
    models = 0
    groups = {}
    for path in files:
        arc = Arc(path)
        sex = path.relative_to(root).parts[0]
        textures = {}
        meshes = []
        for item in arc.entries:
            raw = arc.member_data(item)
            name = arc.data[12+80*item.index:76+80*item.index].split(b"\0")[0].decode("ascii").split("\\")[-1]
            if raw[:4] == b"TEX\0":
                textures[name.lower()] = raw
            if raw[:4] == b"MOD\0":
                meshes.append((name,raw))
        for name,b in meshes:
            models += 1
            ver,bones,nprim,nmat = st.unpack_from("<4H",b,4)
            mat,pr,vb,ib,end = st.unpack_from("<5I",b,0x2c)
            require(ver==212 and 1<=bones<=24 and mat+128*nmat==pr and
                    pr+nprim*48<=vb<ib<end<=len(b),name)
            scale = st.unpack_from("<f",b,0x84+88*bones)[0]
            require(0<scale<1000,"invalid palette scale")
            part = next(k for k,t in enumerate(("body","arm","leg","hair","face","helm","wst")) if t in name)
            groups[part] = groups.get(part,0)+1
            for j in range(nprim):
                _,vc,bits,_,sz,_,v,off,fvf,start,n,*_ = st.unpack_from("<HHIHBB9I",b,pr+j*48)
                mi = (bits>>12)&255
                require(mi<nmat and vb+off+(v+vc)*sz<=ib and ib+2*(start+n)<=end,name)
                material = b[mat+128*mi:mat+128*(mi+1)].split(b"\0")[0].decode("ascii")
                if fvf in BRIDGES:
                    continue
                require(fvf in LAYOUTS and LAYOUTS[fvf][0]==sz,("unsupported FVF",hex(fvf)))
                decal = "make" in material
                layer = (256 if decal else 512 if "eye" in material else
                         1024 if part==4 and material.startswith("XfBA__") else 0)
                tx = (sex+"_"+material[material.index("make"):][:7] if decal else
                      sex+"_skin" if "skin" in material else sex+"_eye" if "eye" in material else name)+"_bm"
                h = tex.parse_tex_header(textures[tx.lower()],tx)
                require(h.format_name in ("BC1","BC3"),"unsupported base map")
                pixels = tex.convert_level0(h,tx)[1]
                stream = vb+off
                verts = b"".join(vertex(b[stream+i*sz:stream+(i+1)*sz],fvf,bones) for i in range(v,v+vc))
                idx = triangles(b[ib+2*start:ib+2*(start+n)],v,vc)
                if not idx:
                    continue
                payload = verts+idx
                texture_offset = (len(payload)+63)&~63
                payload += bytes(texture_offset-len(payload))+pixels
                rows.append(st.pack("<14If16s",start,n,sz,part,bones,append(payload),len(payload),vc,
                                    len(idx)//2,texture_offset,h.width,h.height,int(h.format_name[-1]) | layer,
                                    models,scale,b[stream:stream+16])+hashlib.sha256(payload).digest())
    require(len(rows)<=1200 and models==112 and len(groups)==7,"incomplete creation set")
    catalog = b"".join(sorted(rows))
    header = st.pack("<4sIII32s16x",b"VPM2",len(rows),108,len(blob),hashlib.sha256(catalog).digest())
    print("models",models,groups,"primitives",len(rows),"catalog",len(catalog),"payload",len(blob))
    return header+catalog+blob

def add_starting_armor(root, members):
    # Rebuild the pinned original index without depending on a previous ZIP.
    from pack_v243_boot_resources import add_player_models, raw_arc_key
    base = {}
    add_player_models(root.parents[4], base, {})
    catalog = "native/cpu/player.mrsc"
    original = base[catalog]["inline"]
    rows = {original[i:i+80]:original[i:i+128] for i in range(16,len(original),128)}
    paths = sorted(root.glob("[mf]/663/*.arc"))
    require(len(paths)==10,"incomplete starting armor")
    for path in paths:
        arc = Arc(path)
        members["native/cpu/player/"+path.relative_to(root).as_posix()] = arc.data[:12+80*len(arc.entries)]
        for item, data in arc.iter_members():
            key = raw_arc_key(arc,item)
            require(data[:4] in (b"TEX\0",b"MRL\0",b"MOD\0",b"CTC\0",b"XFS\0")
                    and key.startswith(b"player\\") and len(data)==item.declared_size,item.name)
            digest = hashlib.sha256(data).digest()
            row = key+digest+st.pack("<QII",len(data),7,0)
            require(rows.setdefault(key,row)==row,"conflicting player entry")
            name = "native/cpu/members/"+digest.hex()+".cpu"
            if name not in base:
                members[name] = data
    table = st.pack("<4sHHII",b"MRSC",1,128,len(rows),1)+b"".join(sorted(rows.values()))
    require(hashlib.sha256(table).hexdigest()=="8275273a515242c645ca4cb9699336879aca8e8f71df718fa2c94f97c3565f7c",
            "unexpected starting armor catalog")
    members[catalog] = table

def add_village_and_player_audio(root, boot, members):
    from pack_v243_boot_resources import raw_arc_key
    catalogs = ["native/cpu/catalog.mrsc", "native/cpu/player.mrsc"]
    with zipfile.ZipFile(boot) as base:
        original = base.read(catalogs[0])
        existing = set(base.namelist())
    require(hashlib.sha256(original).hexdigest()=="eb8132497ce5060608ba341417707babf82199f28e198c5fdd4c97ef40b2afdf", "unexpected base catalog")
    tables = [{b[i:i+80]:b[i:i+128] for i in range(16,len(b),128)}
              for b in (original,members[catalogs[1]])]
    kinds = {0x76820d81:1,0x22948394:3,0x242bb29a:4}
    for name in ("loc/arc/village/common.arc","eng/arc/village/common_eng.arc",
                 "loc/arc/quest/vq.arc"):
        arc = Arc(root/name)
        members["native/cpu/nativeNX/"+name] = arc.data[:12+80*len(arc.entries)]
        for item,data in arc.iter_members():
            key = raw_arc_key(arc,item)
            digest = hashlib.sha256(data).digest()
            require(len(data)==item.declared_size and 0<len(data)<=16777216, item.name)
            if name=="loc/arc/quest/vq.arc" and item.type_hash==0x1bbfd18e:
                # The direct path is also used outside the ARC factory.
                rel = item.name.replace("\\","/")+".ext"
                require(rel.startswith("loc/quest/questData/questData_") and
                        rel[-11:-4].isdigit() and len(rel)==len("loc/quest/questData/questData_0000101.ext"),rel)
                direct = (root/rel).read_bytes()
                require(len(direct)==369 and direct[:4]==b"\0\0KC",rel)
                members["native/cpu/nativeNX/"+rel] = direct
            row = key+digest+st.pack("<QII",len(data),kinds.get(item.type_hash,7),0)
            # Mirror native_cpu_store.c's routing for this pinned subset.
            player = (key.startswith((b"sound\\call\\",b"sound\\pts\\")) or
                      (key.startswith(b"effect\\") and not key.startswith(b"effect\\pec\\")))
            require(tables[player].setdefault(key,row)==row and key not in tables[not player],
                    "conflicting village member: "+item.name)
            path = "native/cpu/members/"+digest.hex()+".cpu"
            if path not in existing:
                members[path] = data
    # The filesystem maps nativeNX/arc/player/com to player. Sound keys
    # under sound\se belong to the general catalog even for player voices.
    com = root/"arc/player/com"
    voices = sorted(com.glob("[mf]/vo/*.arc"))
    armor = sorted(com.glob("arm/*.arc"))
    require(len(voices)==48 and len(armor)==22, "incomplete player sound set")
    signatures = {0x79c47b59:b"\x02\0\0\0",0x15d782fb:b"SBKR",0x1bcc4966:b"SRQR"}
    for path in voices + armor:
        arc = Arc(path)
        members["native/cpu/player/"+path.relative_to(com).as_posix()] = arc.data[:12+80*len(arc.entries)]
        for item, data in arc.iter_members():
            key = raw_arc_key(arc,item)
            require(key not in tables[1] and len(data)==item.declared_size and
                    signatures.get(item.type_hash)==data[:4],item.name)
            digest = hashlib.sha256(data).digest()
            row = key+digest+st.pack("<QII",len(data),7,0)
            require(tables[0].setdefault(key,row)==row,"conflicting sound: "+item.name)
            target = "native/cpu/members/"+digest.hex()+".cpu"
            if target not in existing:
                members[target] = data
    for path,rows in zip(catalogs,tables):
        result = st.pack("<4sHHII",b"MRSC",1,128,len(rows),1)+b"".join(sorted(rows.values()))
        expected = ["116900fef11d98718d8ea3f2d5a55adda7a8e434befa7680262679704d0df392","08eafb947192eefe23d3289dfa3671b263f92cef19d96b012da03dba7123db05"]
        require(hashlib.sha256(result).hexdigest()==expected[catalogs.index(path)],path)
        print(path,len(rows),hashlib.sha256(result).hexdigest())
        members[path] = result

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("com",type=Path)
    ap.add_argument("dest",type=Path)
    ap.add_argument("--boot",type=Path,required=True,help="offline v297 base ZIP")
    args = ap.parse_args()
    data = build(args.com)
    # After InlineKeyboard initializes, the game reads its NJDC word list
    # through the CPU file interface before it can proceed to the title.
    members = {"native/player/creation.vpm":data}
    add_starting_armor(args.com, members)
    add_village_and_player_audio(args.com.parents[2], args.boot, members)
    import tex_gxm
    with zipfile.ZipFile(args.boot) as base:
        ttx = base.read("native/title/37941322ed6adee9dec1e1b1303b159b59951fd77dd21b412c3985836cffea6d.ttx")
    require(st.unpack_from("<6I",ttx,88)==(512,16,2,32768,1,32768) and
            hashlib.sha256(ttx[144:]).hexdigest()=="6825b8310ca8537c0f9f9505419511e7a8cb9fd6dea116ae449ac04c1739b67e",
            "invalid HD_demo_hadairo_NOMIP")
    pixels = tex_gxm.unswizzle_level(ttx[144:],512,16,"RGBA8")
    require(hashlib.sha256(pixels).hexdigest()=="9543fd22c481c9d0fe1b7b71e0db86cfc1582861d0f0d70aadb007a169226257",
            "skin palette row order")
    members["native/player/skin.rgba"] = pixels
    for lang in ("eng","fre","ger","ita","spa"):
        path = f"system/swkbd/iwnn/{lang}/dictionary_rabbit0_{lang}.a"
        words = (args.com.parents[2]/path).read_bytes()
        require(words[:4]==b"NJDC" and len(words)>=40,path)
        members["native/cpu/kbd/"+path.split("/iwnn/")[1]] = words
    with zipfile.ZipFile(args.dest,"x") as z:
        for key, value in members.items():
            z.writestr(zipfile.ZipInfo(key),value,compress_type=zipfile.ZIP_DEFLATED,compresslevel=3)
    with zipfile.ZipFile(args.dest) as z:
        for key, value in members.items():
            require(z.read(key)==value,"package mismatch "+key)
    print(args.dest,hashlib.sha256(args.dest.read_bytes()).hexdigest())

if __name__=="__main__":
    main()

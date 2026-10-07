"""Build the client renderer catalog from the supplied game's own resources.

python tools/gen_client_skins.py MAIN.OBB RESOURCES.ASSETS GLOBALGAMEMANAGERS
No game files are modified. Bundle dependencies, mesh names and weapon IDs are
read from assets, not inferred from inventory ownership or memory patterns.
"""
import argparse
import json
import struct
import zipfile
from pathlib import Path

import UnityPy

from remap_skin import content_mappings


def weapon_id(obj):
    raw = obj.get_raw_data()
    n = struct.unpack_from('<I', raw, 28)[0]
    return struct.unpack_from('<i', raw, (32+n+3) & ~3)[0]


def generate(obb, resources, managers):
    env = UnityPy.load(str(resources))
    objects = next(iter(env.files.values())).objects
    manager = next(o.read_typetree() for o in UnityPy.load(str(managers)).objects
                   if o.type.name == 'ResourceManager')
    resource = dict(manager['m_Container'])
    weapons = {}
    mesh_owners = {}
    for path, ref in resource.items():
        parts = path.split('/')
        if len(parts) != 3 or parts[0] != 'weapons' or parts[1] != parts[2]:
            continue
        obj = objects[ref['m_PathID']]
        wid = weapon_id(obj)
        model = path + '_model/l0_lod0'
        if model not in resource or wid < 1 or wid > 200:
            continue
        weapons[wid] = {'id': wid, 'model': model, 'meshes': [], 'skins': {}}
        for mp, mr in resource.items():
            if not mp.startswith(path+'_model/l') or mp.endswith('_c'):
                continue
            go = objects[mr['m_PathID']].read_typetree()
            for c in go.get('m_Component', []):
                component = objects[c['component']['m_PathID']]
                if component.type.name != 'MeshFilter':
                    continue
                mesh = component.read_typetree()['m_Mesh']
                if mesh['m_FileID'] or not mesh['m_PathID']:
                    continue
                name = objects[mesh['m_PathID']].read_typetree()['m_Name']
                mesh_owners.setdefault(name, set()).add(wid)
                if name not in weapons[wid]['meshes']:
                    weapons[wid]['meshes'].append(name)
        # Only single rigid mesh prefabs can replace another knife's geometry.
        go = objects[resource[model]['m_PathID']].read_typetree()
        transform = next(objects[c['component']['m_PathID']].read_typetree()
                         for c in go['m_Component']
                         if objects[c['component']['m_PathID']].type.name == 'Transform')
        weapons[wid]['rigid'] = not transform['m_Children']

    display = json.loads(Path('app/src/main/assets/skins.json').read_text(encoding='utf-8'))
    names = {s['id']: (w['name'], s['name']) for w in display['weapons'] for s in w['skins']}
    bundles, cache, by_cab = {}, {}, {}
    with zipfile.ZipFile(obb) as z:
        entries = [n for n in z.namelist() if n.endswith('.bundle')]

        def inspect(entry):
            if entry in cache:
                return cache[entry]
            e = UnityPy.load(z.read(entry))
            files = [f for f in e.file.files.values() if hasattr(f, 'externals')]
            ab = next(o.read_typetree() for o in e.objects if o.type.name == 'AssetBundle')
            bundles[entry] = {'name': ab['m_Name'], 'entry': entry}
            externals = []
            for f in files:
                by_cab[f.name.lower()] = entry
                externals.extend(x.path.rsplit('/', 1)[-1].lower() for x in f.externals)
            cache[entry] = (externals, set(e.container))
            return cache[entry]

        for entry in entries:
            if '_shared_' in entry:
                inspect(entry)

        def dependencies(entry, stack=()):
            if entry in stack:
                raise ValueError('bundle dependency cycle: '+entry)
            deps, _ = inspect(entry)
            result = []
            for cab in deps:
                if cab not in by_cab:
                    raise ValueError('unresolved dependency '+cab+' in '+entry)
                for d in dependencies(by_cab[cab], stack+(entry,)):
                    if d not in result:
                        result.append(d)
            return result+[entry]

        skipped = []
        for entry in entries:
            if not entry.endswith('_definitions.bundle'):
                continue
            e = UnityPy.load(z.read(entry))
            scripts = {o.path_id: o.read().m_ClassName for o in e.objects if o.type.name == 'MonoScript'}
            defs = {}
            for o in e.objects:
                if o.type.name != 'MonoBehaviour':
                    continue
                t = o.read_typetree()
                if scripts.get(t['m_Script']['m_PathID']) in ('SkinDefinition', 'StatTrackSkinDefinition'):
                    if t.get('_weaponId') in weapons and t.get('_id') in names:
                        defs[t['m_Name']] = (t['_weaponId'], t['_id'])
            for _, t in content_mappings(e):
                key = t['m_Name'].removesuffix('_ContentMapping')
                if key not in defs:
                    continue
                wid, sid = defs[key]
                mats = [r for r in t['Mappings'] if r['Address'] in ('PBR', 'BumpedSpecular', 'BumpedDiffuse', 'Diffuse')]
                if not mats:
                    continue
                group = mats[0]['Group'].lower()
                candidates = [n for n in entries if n.endswith('_content_'+group+'.bundle')]
                if len(candidates) != 1:
                    skipped.append(key)
                    continue
                bundle = candidates[0]
                deps = dependencies(bundle)
                paths = {r['Address']: r['Path'] for r in mats}
                if any(p not in inspect(bundle)[1] for p in paths.values()):
                    raise ValueError('material missing from bundle: '+key)
                wn, sn = names[sid]
                weapons[wid]['name'] = wn
                weapons[wid]['skins'][sn] = {'id': sid, 'bundle': bundle, 'dependencies': deps, 'materials': paths}

    for name, owners in mesh_owners.items():
        if len(owners) > 1:
            for wid in owners:
                weapons[wid]['meshes'].remove(name)
    weapons[70]['name'] = 'Knife'
    selected = [w for w in weapons.values() if w.get('name') and w['meshes']]
    used = {b for w in selected for s in w['skins'].values() for b in s['dependencies']}
    result = {'version': 1, 'fpsLayer': 8, 'weapons': sorted(selected, key=lambda w: w['name']),
              'bundles': {b: bundles[b] for b in sorted(used)}}
    header = '// Generated by tools/gen_client_skins.py from resource meshes.\n#pragma once\n'
    header += 'static const struct { const char* name; int weapon; } client_skin_meshes[] = {\n'
    header += ''.join('    {%s, %d},\n' % (json.dumps(m), w['id']) for w in result['weapons'] for m in w['meshes'])
    Path('app/src/main/cpp/client_skin_meshes.hpp').write_text(header+'};\n', encoding='utf-8')
    print(len(selected), 'weapons,', sum(len(w['skins']) for w in selected), 'skins,', len(used), 'bundles; skipped', len(skipped))
    return result


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('obb'); ap.add_argument('resources'); ap.add_argument('managers')
    ap.add_argument('--out', default='app/src/main/assets/client_skins.json')
    a = ap.parse_args()
    Path(a.out).write_text(json.dumps(generate(a.obb, a.resources, a.managers), ensure_ascii=False, separators=(',', ':')), encoding='utf-8')

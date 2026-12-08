#!/usr/bin/env python3
"""Makes the four SteamVR action sets from the bindings of the set "gunright_walkleft".

L4D2VR/SteamVRActionManifest/ has one action set per combination of LeftHanded and
WalkWithRightStick (as Portal: Revolution VR, d2ce664), each with all actions, so that
everything can be bound on either hand. The bindings of gunright_walkleft (gun in the right hand,
walk with the left stick) are the template; the others follow by role:
  buttons of the right hand  -> the gun hand
  buttons of the left hand   -> the other hand
  the left stick             -> the walk stick (click, Walk, menu directions)
  the right stick            -> the turn stick
Buttons change their name with the hand where the controller has different names (Touch and
Cosmos: a/b on the right, x/y on the left).

Change the bindings of gunright_walkleft, then run: python3 tools/gen_action_sets.py
"""
import json
from pathlib import Path

DIR = Path(__file__).resolve().parents[1] / 'L4D2VR/SteamVRActionManifest'
TEMPLATE = 'gunright_walkleft'
# name: (gun hand, walk stick hand); index in VR: LeftHanded + 2 * WalkWithRightStick
SETS = {
    'gunright_walkleft': ('right', 'left'),
    'gunleft_walkleft': ('left', 'left'),
    'gunright_walkright': ('right', 'right'),
    'gunleft_walkright': ('left', 'right'),
}
SET_NAMES = {
    'gunright_walkleft': 'Portal gun right, walk with the left stick',
    'gunleft_walkleft': 'Portal gun left, walk with the left stick',
    'gunright_walkright': 'Portal gun right, walk with the right stick',
    'gunleft_walkright': 'Portal gun left, walk with the right stick',
}
STICKS = ('joystick', 'thumbstick', 'trackpad')
# Buttons named by hand: right name <-> left name.
HAND_BUTTONS = {'a': 'x', 'b': 'y'}
OTHER = {'left': 'right', 'right': 'left'}


def remap(path, gun, walk, controller):
    """The input path of the template for a set with this gun hand and walk stick hand."""
    parts = path.split('/')  # ['', 'user', 'hand', <hand>, 'input', <name>, ...]
    hand, name = parts[3], parts[5]
    if name in STICKS:
        new_hand = walk if hand == 'left' else OTHER[walk]
    else:
        new_hand = gun if hand == 'right' else OTHER[gun]
        if new_hand != hand and controller != 'knuckles':
            if hand == 'right' and name in HAND_BUTTONS:
                name = HAND_BUTTONS[name]
            elif hand == 'left' and name in HAND_BUTTONS.values():
                name = {v: k for k, v in HAND_BUTTONS.items()}[name]
    parts[3], parts[5] = new_hand, name
    return '/'.join(parts)


def rename_set(value, old, new):
    if isinstance(value, str):
        return value.replace(f'/actions/{old}/', f'/actions/{new}/')
    if isinstance(value, list):
        return [rename_set(v, old, new) for v in value]
    if isinstance(value, dict):
        return {rename_set(k, old, new): rename_set(v, old, new) for k, v in value.items()}
    return value


def write(path, data):
    path.write_text(json.dumps(data, indent=3, ensure_ascii=False, separators=(',', ' : ')) + '\n', newline='\n')


def main():
    manifest_path = DIR / 'action_manifest.json'
    manifest = json.loads(manifest_path.read_text())
    template_actions = [a for a in manifest['actions'] if a['name'].startswith(f'/actions/{TEMPLATE}/')]
    base_actions = [a for a in manifest['actions'] if a['name'].startswith('/actions/base/')]
    manifest['actions'] = base_actions + [rename_set(a, TEMPLATE, s) for s in SETS for a in template_actions]
    manifest['action_sets'] = [{'name': f'/actions/{s}', 'usage': 'leftright'} for s in SETS] + \
                              [{'name': '/actions/base', 'usage': 'hidden'}]
    for loc in manifest['localization']:
        texts = {k: v for k, v in loc.items() if k.startswith(f'/actions/{TEMPLATE}/')}
        new = {'language_tag': loc['language_tag']}
        new.update({f'/actions/{s}': SET_NAMES[s] for s in SETS})
        for s in SETS:
            new.update(rename_set(texts, TEMPLATE, s))
        loc.clear()
        loc.update(new)
    write(manifest_path, manifest)

    for binding_path in sorted(DIR.glob('bindings_*.json')):
        bindings = json.loads(binding_path.read_text())
        controller = bindings['controller_type']
        template = bindings['bindings'][f'/actions/{TEMPLATE}']
        sets = {'/actions/base': bindings['bindings']['/actions/base']}
        for s, (gun, walk) in SETS.items():
            new = rename_set(json.loads(json.dumps(template)), TEMPLATE, s)
            for source in new.get('sources', []):
                source['path'] = remap(source['path'], gun, walk, controller)
            sets[f'/actions/{s}'] = new
        bindings['bindings'] = sets
        write(binding_path, bindings)
        print(f'{binding_path.name}: {len(SETS)} sets, {len(template.get("sources", []))} sources each')


if __name__ == '__main__':
    main()

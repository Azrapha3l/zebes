"""Writes docs/achievements-list.json (the Recomp Achievements events list to paste into the
RecompLauncher developer hub) and the table in docs/Achievements.md from
src/achievements/src/definitions.cpp.

usage: python setup/achievements_list.py
"""
import json
import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC = (ROOT / 'src/achievements/src/definitions.cpp').read_text(encoding='utf-8')
VERSION = re.search(r'project\(Zebes\s+VERSION\s+([0-9.]+)', (ROOT / 'CMakeLists.txt').read_text(encoding='utf-8')).group(1)

# Built-in Recomp Achievements icons for Zebes's glyphs (the list format has no custom glyphs).
ICONS = {'Beam': 'bolt', 'Missile': 'rocket', 'Visor': 'crosshair', 'Suit': 'shield', 'Ball': 'gem',
         'Bomb': 'bomb', 'Tank': 'heart', 'Jump': 'steps', 'Grapple': 'anchor', 'Relic': 'book', 'Key': 'key',
         'Cell': 'bolt', 'Stat': 'medal', 'Star': 'star', 'Ship': 'rocket'}
GAMES = {'M1': 'Metroid Prime', 'M2': 'Metroid Prime 2: Echoes', 'M3': 'Metroid Prime 3: Corruption'}

entry = re.compile(r'(?:have|cap|amount|count)\("([a-z0-9_]+)", (M[123]), "((?:[^"\\]|\\.)*)", "((?:[^"\\]|\\.)*)", '
                   r'(\d+), (\w+),')
rows = [m.groups() for m in entry.finditer(SRC)]
# Copies made in code (cells9 from cells1).
for m in re.finditer(r'Achievement (\w+) = (\w+);\n((?:  \1\.\w+ = [^;]+;\n)+)', SRC):
    base = next(r for r in rows if r[0] == re.search(r'Achievement ' + m.group(2) + r' = count\("([a-z0-9_]+)"', SRC).group(1))
    fields = dict(re.findall(r'\.(\w+) = ([^;]+);', m.group(3)))
    rows.insert(rows.index(base) + 1, (
        fields['id'].strip('"'), base[1], fields.get('name', base[2]).strip('"'),
        fields.get('description', base[3]).strip('"'), fields.get('points', base[4]), base[5]))

ids = [r[0] for r in rows]
assert len(ids) == len(set(ids)), 'duplicate ids'
achievements = []
for n, (aid, game, name, desc, pts, icon) in enumerate(rows, start=1):
    achievements.append({'id': n, 'title': name, 'description': f'{GAMES[game]}: {desc}', 'points': int(pts),
                         'event': aid, 'icon': ICONS[icon]})
doc = {'format': 1, 'game': 'zebes', 'source': 'events', 'versions': f'>={VERSION}', 'achievements': achievements}
(ROOT / 'docs/achievements-list.json').write_text(json.dumps(doc, indent=2) + '\n', encoding='utf-8')

table = ['| Game | Event id | Name | Description | Points |', '| --- | --- | --- | --- | --- |']
for aid, game, name, desc, pts, icon in rows:
    table.append(f'| {GAMES[game].split(":")[0].replace("Metroid ", "")} | `{aid}` | {name} | {desc} | {pts} |')
md = ROOT / 'docs/Achievements.md'
text = md.read_text(encoding='utf-8')
start, end = '<!-- achievements table -->', '<!-- end achievements table -->'
text = text[:text.index(start) + len(start)] + '\n' + '\n'.join(table) + '\n' + text[text.index(end):]
md.write_text(text, encoding='utf-8')
print(f'{len(rows)} achievements, {sum(int(r[4]) for r in rows)} points')

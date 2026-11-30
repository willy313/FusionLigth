#!/usr/bin/env python3
"""Builds tools/menu_editor/index.html: every action, condition, expression and property of Lumen on one page, with the
menus laid out open, for editing texts and layout and copying the changes back. Reads extension/gen_ext_json.py, so run
it again after the menus change:  python3 tools/menu_editor/build.py"""
import json, os, sys
here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(here, "..", "..", "extension"))
import gen_ext_json as g

def item(x, kind):
    d = {"fn": x.fn, "label": x.label, "title": x.title, "params": [list(p) for p in x.params], "group": x.group}
    if kind == "exp": d["ret"] = x.ret
    if kind == "cond": d["trigger"] = x.trigger
    return d

def spec(entries):
    out = []
    for e in entries:
        if isinstance(e, tuple): out.append({"sub": e[0], "items": spec(e[1])})
        else: out.append(e)
    return out

def cond_menu():
    groups = {}
    for c in g.CONDITIONS: groups.setdefault(c.group, []).append(c.fn)
    return [{"sub": k, "items": v} for k, v in groups.items()]

data = {
    "actions": [item(a, "act") for a in g.ACTIONS], "conditions": [item(c, "cond") for c in g.CONDITIONS],
    "expressions": [item(x, "exp") for x in g.EXPRESSIONS],
    "menus": {"actions": spec(g.ACTION_MENU), "conditions": cond_menu(), "expressions": spec(g.EXPRESSION_MENU)},
    "hidden": {"actions": sorted(g.RETIRED_ACTIONS)},
    "props": [{"kind": p[0], "title": p[1], "info": p[2]} for p in g.PROPERTIES],
}
src = open(os.path.join(here, "template.html"), encoding="utf-8").read()
blob = json.dumps(data, ensure_ascii=False).replace("</", "<\\/")
open(os.path.join(here, "index.html"), "w", encoding="utf-8").write(src.replace("/*DATA*/null", blob))
print("wrote", os.path.join(here, "index.html"))

# Generates skk-min-rules.txt: the standard SKK romaji->hiragana rules, one "key kana" per line.
import io
rows = {}
def add(k, v): rows[k] = v
V = "aiueo"
def row(c, kana):
    for v, k in zip(V, kana): add(c + v, k)
row("", "あいうえお")
row("k", "かきくけこ"); row("g", "がぎぐげご"); row("s", "さしすせそ"); row("z", "ざじずぜぞ")
row("t", "たちつてと"); row("d", "だぢづでど"); row("n", "なにぬねの"); row("h", "はひふへほ")
row("b", "ばびぶべぼ"); row("p", "ぱぴぷぺぽ"); row("m", "まみむめも"); row("r", "らりるれろ")
add("wa", "わ"); add("wu", "う"); add("wo", "を")
add("wi", "うぃ"); add("we", "うぇ")
add("ya", "や"); add("yu", "ゆ"); add("yo", "よ")
for c, k in [("sh", "しゃしぃしゅしぇしょ"), ("ch", "ちゃちぃちゅちぇちょ"), ("j", "じゃじぃじゅじぇじょ"),
             ("f", "ふぁふぃふふぇふぉ")]:
    pass
def youon(c, base):
    # base: kana of the i row; ya yi yu ye yo
    for v, s in zip("a i u e o".split(), ["ゃ", "ぃ", "ゅ", "ぇ", "ょ"]): add(c + "y" + v, base + s)
for c, b in [("k", "き"), ("g", "ぎ"), ("s", "し"), ("z", "じ"), ("t", "ち"), ("d", "ぢ"), ("n", "に"),
             ("h", "ひ"), ("b", "び"), ("p", "ぴ"), ("m", "み"), ("r", "り")]:
    youon(c, b)
for v, s in zip("a i u e o".split(), ["ゃ", "ぃ", "ゅ", "ぇ", "ょ"]):
    add("sh" + v, "し" + s); add("ch" + v, "ち" + s); add("cy" + v, "ち" + s)
    add("j" + v, "じ" + s); add("th" + v, "て" + s); add("dh" + v, "で" + s)
    add("x" + "y" + v, {"a": "ゃ", "i": "ぃ", "u": "ゅ", "e": "ぇ", "o": "ょ"}[v])
    add("f" + v, "ふ" + {"a": "ぁ", "i": "ぃ", "u": "", "e": "ぇ", "o": "ぉ"}[v])
add("shi", "し"); add("chi", "ち"); add("tsu", "つ"); add("fu", "ふ"); add("ji", "じ")
add("ja", "じゃ"); add("ju", "じゅ"); add("jo", "じょ"); add("je", "じぇ")
add("sha", "しゃ"); add("shu", "しゅ"); add("sho", "しょ"); add("she", "しぇ")
add("cha", "ちゃ"); add("chu", "ちゅ"); add("cho", "ちょ"); add("che", "ちぇ")
add("ji", "じ"); add("jyi", "じぃ")
for v, s in zip("a i u e o".split(), ["ぁ", "ぃ", "ぅ", "ぇ", "ぉ"]): add("x" + v, s)
add("xtu", "っ"); add("xtsu", "っ"); add("xwa", "ゎ"); add("xka", "ゕ"); add("xke", "ゖ")
add("nn", "ん"); add("n'", "ん")
add(",", "、"); add(".", "。"); add("-", "ー"); add("[", "「"); add("]", "」")
for k in ["fu"]: pass
with io.open("skk-min-rules.txt", "w", encoding="utf-8", newline="\n") as f:
    for k in sorted(rows): f.write("%s %s\n" % (k, rows[k]))
print(len(rows), "rules")

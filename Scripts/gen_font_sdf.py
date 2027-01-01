#!/usr/bin/env python3
"""从 TTF 生成 UI 用的 8-bit SDF 字形头文件（离线工具，运行时零依赖）。

约定：
  - 以 em_src 字号光栅化（2x 超采样后降采样，提高距离场精度）
  - sdf8 = 128 + sd/spread*127，sd>0 在字形内侧（墨迹内为正）
  - 运行时按 ink_h 缩放，coverage = clamp(0.5 + sd_src*scale, 0, 1)
"""
import sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont

INF = 1e20


def edt1d(f, d, v, z, n):
    """Felzenszwalb 1D  squared distance transform."""
    k = 0
    v[0] = 0
    z[0] = -INF
    z[1] = INF
    for q in range(1, n):
        while True:
            s = ((f[q] + q * q) - (f[v[k]] + v[k] * v[k])) / (2 * q - 2 * v[k])
            if s <= z[k]:
                k -= 1
                if k < 0:
                    break
            else:
                break
        k += 1
        v[k] = q
        z[k] = s
        z[k + 1] = INF
    k = 0
    for q in range(n):
        while z[k + 1] < q:
            k += 1
        d[q] = (q - v[k]) * (q - v[k]) + f[v[k]]


def distance_transform(binary):
    """二值图的带符号距离（外侧为正），单位=像素。"""
    h, w = binary.shape
    f = np.where(binary, 0.0, INF)
    d = np.zeros_like(f)
    v = np.zeros(max(h, w) + 1, dtype=np.int64)
    z = np.zeros(max(h, w) + 2, dtype=np.float64)
    for row in range(h):
        edt1d(f[row].copy(), d[row], v, z, w)
    for col in range(w):
        edt1d(d[:, col].copy(), f[:, col], v, z, h)
    inside = np.sqrt(np.maximum(f, 0.0))

    f2 = np.where(~binary, 0.0, INF)
    d2 = np.zeros_like(f2)
    for row in range(h):
        edt1d(f2[row].copy(), d2[row], v, z, w)
    for col in range(w):
        edt1d(d2[:, col].copy(), f2[:, col], v, z, h)
    outside = np.sqrt(np.maximum(f2, 0.0))
    return outside - inside  # 约定：墨迹内为正、外侧为负（inside=到最近墨迹的距离） 


def main():
    font_path = sys.argv[1]
    out = sys.argv[2]
    em_src = int(sys.argv[3]) if len(sys.argv) > 3 else 128
    spread = int(sys.argv[4]) if len(sys.argv) > 4 else 6
    glyphs = sys.argv[5] if len(sys.argv) > 5 else "0123456789%.:W"
    ss = 2                       # 超采样倍数
    pad = spread + 2

    font = ImageFont.truetype(font_path, em_src * ss)
    asc, desc = font.getmetrics()
    items = []
    blobs = []
    for ch in glyphs:
        if ch == ' ':
            items.append(dict(ch=ch, x0=0, y0=0, w=0, h=0, adv=int(font.getlength(" ") * ss / ss), ox=0, oy=0))
            continue
        probe = Image.new("L", (1, 1))
        dr = ImageDraw.Draw(probe)
        bb = dr.textbbox((0, 0), ch, font=font)
        gw, gh = bb[2] - bb[0], bb[3] - bb[1]
        canvas = Image.new("L", (bb[2] + pad * 2 * ss, bb[3] + pad * 2 * ss), 0)
        cd = ImageDraw.Draw(canvas)
        cd.text((pad * ss - bb[0], pad * ss - bb[1]), ch, font=font, fill=255)
        small = canvas.resize((canvas.width // ss, canvas.height // ss), Image.LANCZOS)
        a = np.asarray(small, dtype=np.float64)
        sd = distance_transform(a > 127.0) / ss
        q = np.clip(np.round(128.0 + sd / spread * 127.0), 0, 255).astype(np.uint8)
        # 记录相对 pen origin 的偏移
        ox = bb[0] // ss - pad
        oy = bb[1] // ss - pad
        items.append(dict(ch=ch, x0=0, y0=0, w=q.shape[1], h=q.shape[0],
                          adv=int(round(font.getlength(ch) / ss)), ox=ox, oy=oy,
                          ink_top=bb[1] // ss, ink_h=(bb[3] - bb[1]) // ss))
        blobs.append(q)

    # 打包成一维 atlas（顺序拼接，省内存也省头部体积）
    atlas = np.concatenate([b.reshape(-1) for b in blobs]) if blobs else np.zeros(1, dtype=np.uint8)
    off = 0
    for it, b in zip(items, blobs):
        it["off"] = off
        off += b.size

    lines = []
    lines.append("/* 自动生成：请勿手工编辑。来源 gen_font_sdf.py，字体 %s，em=%d，spread=%d */" % (font_path, em_src, spread))
    lines.append("#ifndef TB_UI_FONT_SDF_H")
    lines.append("#define TB_UI_FONT_SDF_H")
    lines.append("#define TB_FONT_EM_SRC %d" % em_src)
    lines.append("#define TB_FONT_SPREAD %d" % spread)
    lines.append("#define TB_FONT_NGLYPH %d" % len(items))
    ref = next((it for it in items if it["ch"] == "0"), items[0])
    # 参考墨迹盒：以 '0' 的墨迹顶(相对 ascender 线)/墨迹高作为布局基准（源图像素）
    lines.append("#define TB_FONT_REF_TOP %d" % ref["ink_top"])
    lines.append("#define TB_FONT_REF_H %d" % ref["ink_h"])
    lines.append("#define TB_FONT_PAD %d" % pad)
    lines.append("static const unsigned char tb_font_atlas[] = {")
    for i in range(0, len(atlas), 24):
        lines.append(",".join(str(int(v)) for v in atlas[i:i + 24]) + ",")
    lines.append("};")
    lines.append("struct tb_font_glyph { char ch; int off, w, h, x0, y0, adv, ox, oy; };")
    lines.append("static const struct tb_font_glyph tb_font_glyphs[TB_FONT_NGLYPH] = {")
    for it in items:
        lines.append("{'%s',%d,%d,%d,0,0,%d,%d,%d}," % (it["ch"] if it["ch"] != "'" else "\\'",
                                                        it.get("off", 0), it["w"], it["h"],
                                                        it["adv"], it["ox"], it["oy"]))
    lines.append("};")
    lines.append("#endif")
    open(out, "w").write("\n".join(lines) + "\n")
    print("glyphs=%d atlas=%d bytes -> %s" % (len(items), atlas.size, out))


if __name__ == "__main__":
    main()

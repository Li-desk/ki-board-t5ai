"""Generate the AI chat avatar: a little yellow duck (transparent, 40x40).

Drawn at 4x and downsampled with LANCZOS for antialiasing. The duck follows the
reference picture: round head/body, two black bean eyes, orange flat bill,
orange cheeks, small wings, a top knot and a signal arc over the head.

Output: ai_icon.png in the current directory.
"""
from PIL import Image, ImageDraw

SIZE = 40
S = 4  # supersample factor
W = SIZE * S

BODY = (255, 201, 60, 255)      # duck yellow
BODY_DARK = (246, 183, 45, 255)  # wing / tail shade
BILL = (245, 150, 60, 255)      # orange bill & cheeks
INK = (45, 45, 45, 255)         # eyes & signal arc
HI = (255, 255, 255, 230)       # eye highlight


def e(draw, box, fill, outline=None, width=1):
    draw.ellipse([v * S for v in box], fill=fill, outline=outline, width=width * S)


def rr(draw, box, radius, fill):
    draw.rounded_rectangle([v * S for v in box], radius=radius * S, fill=fill)


def main():
    im = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)

    # body: one rounded blob, slightly narrower at the bottom
    rr(d, (9, 7, 31, 31), 12, BODY)
    # head blends into body (a wide ellipse on top)
    e(d, (7, 5, 33, 25), BODY)

    # tail / feet: three small lobes at the bottom
    e(d, (13, 27, 20, 36), BODY_DARK)
    e(d, (18, 28, 25, 37), BODY_DARK)
    e(d, (23, 27, 30, 36), BODY_DARK)

    # wings
    e(d, (6, 18, 13, 27), BODY_DARK)
    e(d, (27, 18, 34, 27), BODY_DARK)

    # top knot (small curled tuft on the upper right)
    e(d, (25, 2, 30, 8), BODY)
    d.arc([23 * S, 1 * S, 31 * S, 9 * S], start=200, end=60, fill=BODY, width=2 * S)

    # signal arc over the upper left of the head (thin arc + dot, like a
    # small "wifi" mark). Keep it thin so it survives the 40x40 downscale.
    d.arc([9 * S, 1 * S, 18 * S, 10 * S], start=205, end=335, fill=INK, width=S)
    e(d, (13, 7, 15, 9), INK)

    # eyes
    e(d, (14, 15, 18, 19), INK)
    e(d, (22, 15, 26, 19), INK)
    e(d, (15, 15, 16, 16), HI)
    e(d, (23, 15, 24, 16), HI)

    # cheeks
    e(d, (10, 20, 15, 23), BILL)
    e(d, (25, 20, 30, 23), BILL)

    # flat bill
    e(d, (16, 20, 24, 24), BILL)

    im = im.resize((SIZE, SIZE), Image.LANCZOS)
    im.save("ai_icon.png")
    print("saved ai_icon.png", im.size, im.mode)


if __name__ == "__main__":
    main()

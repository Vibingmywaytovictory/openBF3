import statistics
import sys

from look_shot_colours import read_png


def luma(line, x):
    return 0.299 * line[x] + 0.587 * line[x + 1] + 0.114 * line[x + 2]


def spreads(path):
    width, height, channels, rows = read_png(path)
    centre, ring = [], []
    for y, line in enumerate(rows):
        for px in range(width):
            x = px * channels
            if 2 * width <= 5 * px < 3 * width and 2 * height <= 5 * y < 3 * height:
                centre.append(luma(line, x))
            elif not (width <= 5 * px < 4 * width and height <= 5 * y < 4 * height):
                ring.append(luma(line, x))
    return statistics.pstdev(centre), statistics.pstdev(ring)


def main(argv):
    if len(argv) != 2:
        print('usage: look_decal_contrast.py <png>')
        return 2
    centre, ring = spreads(argv[1])
    shown = centre > ring
    print('look decal contrast %s: luma spread %.3f in the centre fifth, %.3f in the outer ring %s'
          % (argv[1], centre, ring, 'ok' if shown else 'FAIL'))
    return 0 if shown else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv))

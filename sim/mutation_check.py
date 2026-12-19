#!/usr/bin/env python3
"""Sanity check of the test harness itself: plant one bug at a time into a copy of
the core and make sure the differential tests notice it.

    python3 mutation_check.py [--n 150]

Everything is built in ~/fullsim_tmp/mut; the real core is not touched.
"""
import os, re, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
WORK = os.path.expanduser('~/fullsim_tmp/mut')

MUT = [
    ('subx borrow ignores C', '(a < b) || (c && a == b)', '(a < b)'),
    ('addx carry ignores C', '(t < a) || (c && t == a)', '(t < a)'),
    ('neg computes not', 'case 0x03: r[r1] = 0u - r[r2]; break;', 'case 0x03: r[r1] = ~r[r2]; break;'),
    ('cmpu <= instead of <', 'SETC(cpu, r[r1] < r[r2]); break;                    /* cmpu */', 'SETC(cpu, r[r1] <= r[r2]); break;'),
    ('add writes the wrong register', 'case 0x0a: r[r1] += r[r2]; break;', 'case 0x0a: r[r2] += r[r1]; break;'),
    ('sra3 masks the count with 15', '>> (imm & 31)); break;              /* sra3 */', '>> (imm & 15)); break;'),
    ('ldb zero-extends', 'r[r1] = (uint32_t)(int32_t)(int8_t)t; break;    /* ldb  */', 'r[r1] = t & 0xff; break;'),
    ('bltz taken on zero', 'if ((int32_t)r[r2] < 0) return pc + (simm << 2); break;      /* bltz */', 'if ((int32_t)r[r2] <= 0) return pc + (simm << 2); break;'),
    ('mulwlo not sign-extending the 16-bit operand',
     'case 3: p = (int64_t)s1 * (int64_t)(int16_t)s2;', 'case 3: p = (int64_t)s1 * (int64_t)(uint16_t)s2;'),
    ('beq displacement not shifted', 'if (r[r1] == r[r2]) return pc + (simm << 2); break;                   /* beq  */',
     'if (r[r1] == r[r2]) return pc + (simm << 1); break;'),
]


def main():
    n = 150
    if '--n' in sys.argv:
        n = int(sys.argv[sys.argv.index('--n') + 1])
    shutil.rmtree(WORK, ignore_errors=True)
    os.makedirs(WORK)
    src = open(os.path.join(HERE, 'm32r_core.c')).read()
    caught = 0
    for name, old, new in MUT:
        if src.count(old) != 1:
            print('MUTATION NOT APPLICABLE (%d matches): %s' % (src.count(old), name))
            continue
        open(os.path.join(WORK, 'm32r_core.c'), 'w').write(src.replace(old, new))
        for f in ('m32r_core.h', 'coretest.c', 'loadimg.c', 'loadimg.h'):
            shutil.copy(os.path.join(HERE, f), WORK)
        subprocess.check_call(['gcc', '-O2', '-o', 'coretest', 'coretest.c', 'm32r_core.c', 'loadimg.c'], cwd=WORK)
        env = dict(os.environ, CORETEST_BIN=os.path.join(WORK, 'coretest'))
        p = subprocess.run([sys.executable, os.path.join(HERE, 'difftest.py'), 'corpus1', '--n', str(n),
                            '--work', os.path.join(WORK, 'w'), '--results', os.path.join(WORK, 'r')],
                           env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        m = re.search(r'mismatching programs=(\d+)', p.stdout.decode('latin1'))
        k = int(m.group(1)) if m else -1
        print('%-48s -> %d of %d programs mismatch %s' % (name, k, n, '(caught)' if k > 0 else '*** NOT CAUGHT ***'))
        caught += k > 0
    print('MUTATIONS caught=%d of %d' % (caught, len(MUT)))
    return 0 if caught == len(MUT) else 1


if __name__ == '__main__':
    sys.exit(main())

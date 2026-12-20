"""Generate a test harness for the diagnostic log serializer."""
import argparse
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument('--out', type=Path, default=PROJECT/'build/host-reliability')
args = parser.parse_args()
args.out.mkdir(parents=True, exist_ok=True)
source = (PROJECT/'src/diag.c').read_text(encoding='utf-8')
start = source.index('static const char *\ncase_str_search')
end = source.index('int\nbfpilot_diag_get_memory_info', start)
prefix = '''#include <strings.h>
#include <time.h>
#include "log_ring.h"
static log_ring_t g_log_ring;
static int g_diag_lock;
static int pthread_mutex_lock(int *p){(void)p;return 0;}
static int pthread_mutex_unlock(int *p){(void)p;return 0;}
static size_t allocation_capacity;
static void *guarded_malloc(size_t size){
 allocation_capacity=size;unsigned char *p=malloc(size+32);
 if(p)memset(p+size,0xa5,32);return p;
}
#define malloc guarded_malloc
'''
(args.out/'diag_log_impl.inc').write_text(prefix+source[start:end]+'\n#undef malloc\n', encoding='utf-8')
print(args.out)

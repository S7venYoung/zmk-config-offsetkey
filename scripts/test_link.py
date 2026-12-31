"""Host-side unit tests for Offsetkey Link framing, CRC32, and ATT visibility filter."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
inc = str(root / 'include')
link = str(root / 'src/link')

with tempfile.TemporaryDirectory() as tmp:
    binary = Path(tmp) / 'test_link'
    subprocess.run(
        ['cc', '-std=c11', '-Werror', '-Wall', '-I', inc, '-I', link, '-x', 'c', '-', '-o', str(binary)],
        check=True,
        text=True,
        input=r'''
#include <assert.h>
#include "offsetkey_link.h"
struct bt_conn { int id; };
struct bt_uuid { unsigned v; };
struct bt_gatt_attr { const struct bt_uuid *uuid, *user_data; };
#define BT_ID_DEFAULT 0
#define BT_GATT_ITER_CONTINUE 1
#define BT_UUID_128_ENCODE(a,b,c,d,e) (a)
#define BT_UUID_DECLARE_128(n) (&(const struct bt_uuid){n})
#define BT_UUID_GATT_PRIMARY BT_UUID_DECLARE_128(1)
#define BT_UUID_GATT_SECONDARY BT_UUID_DECLARE_128(2)
#define BT_UUID_GATT BT_UUID_DECLARE_128(3)
#define BT_UUID_GAP BT_UUID_DECLARE_128(4)
#define bt_uuid_cmp(a,b) ((a)->v!=(b)->v)
typedef uint8_t (*bt_gatt_attr_func_t)(const struct bt_gatt_attr *, uint16_t, void *);
static void bt_gatt_foreach_attr(uint16_t, uint16_t, bt_gatt_attr_func_t, void *);
#include "phone_filter.h"
static void bt_gatt_foreach_attr(uint16_t start,uint16_t end,bt_gatt_attr_func_t cb,void *data){
    const unsigned table[]={0,4,0,3,0,0x1812,0,0,55,0,OFFSETKEY_LINK_UUID(0),0,99,0};
    for(int i=start;i<=end && i<14;i++){
        struct bt_gatt_attr a={table[i]?BT_UUID_GATT_PRIMARY:BT_UUID_DECLARE_128(9),BT_UUID_DECLARE_128(table[i])};
        if(!cb(&a,i,data))break;
    }
}
static uint8_t visit(const struct bt_gatt_attr *a,uint16_t h,void *data){
    *(unsigned *)data|=1u<<h; return 1;
}
int main(void){
    struct bt_conn pc={0}, phone={1};
    unsigned seen=0;
    offsetkey_foreach(&pc,1,13,visit,&seen);assert(seen==0x3ffe);
    seen=0;offsetkey_foreach(&phone,1,13,visit,&seen);assert(seen==0xc1e);
    struct ok_vlink_rx rx={0};
    uint8_t p[51]={'V','T',1,OK_VT_DATA,0}, frag[21]={0};
    for(int i=5;i<51;i++)p[i]=(uint8_t)i;
    for(int n=11;n<=51;n++){
        for(int i=0;i<n;i+=19){
            int left=n-i,take=left>19?19:left;
            frag[0]=(uint8_t)((i==0?128:0)|(left<=19?64:0)|(i/19));
            memcpy(frag+1,p+i,(size_t)take);
            assert(ok_vlink_feed(&rx,frag,(size_t)(take+1))==(left<=19?n:0));
        }
        assert(!memcmp(p,rx.buf,(size_t)n));
    }
    assert(ok_crc32((const uint8_t*)"123456789",9)==0xCBF43926u);
    assert(ok_clock_ok(20818, 43200));
    assert(!ok_clock_ok(100, 0));
    return 0;
}
''',
    )
    subprocess.run([str(binary)], check=True)
print('Offsetkey Link host tests passed')

"""Run the module's own wire routines on a fake register file, without hardware."""
from pathlib import Path
import subprocess

driver = Path("mt6379_pd.c").read_text()
wire = driver[driver.index("static int pd_bulk_read("):driver.index("static int poll_alert(")]
wire += driver[driver.index("static int check_reset_status("):driver.index("static int init_port(")]
header = r"""
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "policy.h"
typedef uint8_t u8;
typedef uint16_t u16;
typedef int atomic_t;
#define atomic_set(v, i) (*(v) = (i))
#define atomic_xchg(v, i) ({ int _old = *(v); *(v) = (i); _old; })
#define MT_REG(r) (0x400 + (r))
#define TCPC_ALERT_TX_FAILED 0x0010
#define TCPC_ALERT_TX_DISCARDED 0x0020
#define TCPC_ALERT_TX_SUCCESS 0x0040
#define TCPC_FAULT_STATUS 0x1f
#define TCPC_FAULT_STATUS_ALL_REG_RST_TO_DEFAULT 0x80
#define TCPC_RX_BYTE_CNT 0x30
#define TCPC_TX_BYTE_CNT 0x51
#define TCPC_TRANSMIT 0x50
#define TCPC_TRANSMIT_RETRY 0x30
#define PD_REV20 1
#define PD_DATA_REQUEST 2
#define PD_DATA_SOURCE_CAP 1
#define FIELD_PREP(m,n) (((n)<<__builtin_ctz(m))&(m))
#define BIT(n) (1u<<(n))
#define min_t(t, a, b) ((t)(a) < (t)(b) ? (t)(a) : (t)(b))
#define pd_header_cnt(h) (((h)>>12)&7)
#define pd_header_type(h) ((h)&31)
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x,y) ((x)=(y))
#define to_pd(t) ((t)->pd)
#define le16_to_cpu(x) (x)
#define le32_to_cpu(x) (x)
#define cpu_to_le16(x) (x)
_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "little endian mock");
enum mt_tx_pending {MT_TX_NONE = 0, MT_TX_SOP, MT_TX_HARD_RESET};
enum tcpm_transmit_type {TCPC_TX_SOP, TCPC_TX_HARD_RESET=5};
enum tcpm_transmit_status {TCPC_TX_SUCCESS=0, TCPC_TX_DISCARDED=1, TCPC_TX_FAILED=2};
struct pd_message {uint16_t header; uint32_t payload[7];};
struct regmap;
struct mt_pd {unsigned int caps[7]; int failed; int pps; atomic_t tx_pending; struct regmap *map; int port;};
struct tcpc_dev {struct mt_pd *pd;};
static u8 mem[0x480];
static int fault, receives, sends;
static struct pd_message received;
static void put_unaligned_le16(unsigned int h,u8 *buf){buf[0]=h;buf[1]=h>>8;}
static unsigned get_unaligned_le16(u8 *buf){return buf[0]|(buf[1]<<8);}
static int regmap_bulk_write(struct regmap *m,int a,const u8 *b,unsigned n){
 (void)m;
 assert(n>=1 && n<=4 && a>=0x451 && a+n<=0x470);
 if(fault==a)return -EIO;
 memcpy(mem+a,b,n);return 0;
}
static int reset_writes, stuck;
static int regmap_read(struct regmap *m,int a,unsigned *v){
 (void)m;
 assert(a==0x41f);if(fault==a)return -EIO;*v=mem[a];return 0;
}
static int regmap_write(struct regmap *m,int a,int v){
 (void)m;
 if(a==0x41f){assert(v==128);reset_writes++;if(!stuck)mem[a]&=~v;return 0;}
 assert(a==0x450);sends++;mem[a]=v;return 0;
}
static int regmap_bulk_read(struct regmap *m,int a,u8 *b,unsigned n){
 (void)m;
 assert(n>=1 && n<=4 && a>=0x430 && a+n<=0x450);
 if(fault==a)return -EIO;
 memcpy(b,mem+a,n);return 0;
}
static void tcpm_pd_receive(int port,struct pd_message *m,int sop){
 assert(port==1 && sop==0);received=*m;receives++;
}
"""
cases = r"""
int main(void){
 struct mt_pd p={.map=(struct regmap *)mem,.port=1};
 struct tcpc_dev t={&p};
 struct pd_message req={.header=0x1002,.payload={0x100320c8}};
 u8 *rx=mem+0x430;
 for(int i=0;i<256;i++){
  reset_writes=0;mem[0x41f]=i;
  assert(check_reset_status(&p)==((i==0||i==128)?0:-EIO));
  assert(reset_writes==(i==128));
  assert(mem[0x41f]==(i==128?0:i));
 }
 stuck=1;mem[0x41f]=128;assert(check_reset_status(&p)==-EIO);
 fault=0x41f;assert(check_reset_status(&p)==-EIO);fault=0;
 puts("TCPC startup reset and fault checks passed");
 assert(transmit(&t,TCPC_TX_SOP,&req,2)==-EINVAL && !sends);
 for(unsigned n=0;n<=7;n++){
  rx[0]=3+4*n;rx[1]=0;
  put_unaligned_le16((n<<12)|1,rx+2);
  for(unsigned i=0;i<28;i++)rx[4+i]=i;
  memcpy(rx+4,&(uint32_t){0x1912c},4);
  assert(!receive(&p));
  assert(!memcmp(received.payload,rx+4,4*n));
  assert(received.header==((n<<12)|1));
 }
 assert(receives==8 && source_ma(p.caps[0])==3000);
 assert(!transmit(&t,TCPC_TX_SOP,&req,2));
 assert(sends==1 && mem[0x450]==0x20 && mem[0x451]==6);
 assert(mem[0x452]==2 && mem[0x453]==0x10 && !memcmp(mem+0x454,req.payload,4));
 fault=0x451;assert(transmit(&t,TCPC_TX_SOP,&req,2)==-EIO && sends==1);
 fault=0x434;assert(receive(&p)==-EIO && receives==8);
 fault=0x430;assert(receive(&p)==-EIO && receives==8);
 fault=0;
 for(int i=0;i<256;i++){
  rx[0]=i;
  if(i!=31)assert(receive(&p)==-EBADMSG);
 }
 assert(receives==8);
 rx[0]=31;rx[1]=1;assert(receive(&p)==-EBADMSG);
 rx[1]=0;memcpy(rx+4,&(uint32_t){0x6412c},4);
 assert(!receive(&p) && !source_ma(p.caps[0]));
 assert(transmit(&t,TCPC_TX_SOP,&req,2)==-EINVAL && sends==1);
 p.failed=1;assert(transmit(&t,TCPC_TX_SOP,&req,2)==-EIO);
 p.failed=0;
 enum tcpm_transmit_status st;
 /* Hard reset 0x0050 -> SUCCESS only when MT_TX_HARD_RESET is pending */
 assert(!transmit(&t,TCPC_TX_HARD_RESET,NULL,2) && p.tx_pending==MT_TX_HARD_RESET);
 assert(classify_tx_alert(0x0050, p.tx_pending, &st) && st==TCPC_TX_SUCCESS);
 /* SOP 0x0050 or 0x0010 -> FAILED; 0x0020 -> DISCARDED; 0x0040 -> SUCCESS */
 assert(classify_tx_alert(0x0050, MT_TX_SOP, &st) && st==TCPC_TX_FAILED);
 assert(classify_tx_alert(0x0010, MT_TX_SOP, &st) && st==TCPC_TX_FAILED);
 assert(classify_tx_alert(0x0020, MT_TX_SOP, &st) && st==TCPC_TX_DISCARDED);
 assert(classify_tx_alert(0x0040, MT_TX_SOP, &st) && st==TCPC_TX_SUCCESS);
 assert(!classify_tx_alert(0x0001, MT_TX_SOP, &st));
 puts("Mock TCPCI RX/TX, hard-reset 0x0050, and failure tests passed");
}
"""
subprocess.run(["cc", "-x", "c", "-std=c11", "-Wall", "-Werror", "-O1",
                "-fsanitize=undefined,bounds", "-fno-sanitize-recover=all",
                "-o", "test-frames", "-"], input=header+wire+cases,
               text=True, check=True)
subprocess.run(["./test-frames"], check=True)

/* Host-only transport regression test; no phone needed.
 * gcc -Wall -Wextra -Werror -O2 -I kernel/wip archive/prototypes/tests/fptool_test.c -o /tmp/fptool_test
 * /tmp/fptool_test 1 info          # failed init must not reach bio commands
 * /tmp/fptool_test 0 info          # inspection must not empty the DB
 * /tmp/fptool_test 0 build-info    # must not initialise the sensor
 * /tmp/fptool_test 0 challenge     # must not initialise the sensor
 * /tmp/fptool_test 2 collect-authorized # progress and match must survive sensor sleep
 */
#include <fcntl.h>
#include <sys/ioctl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fpc1541_tee.h"
static int mode, calls, clears, samples;
static int mock_open(const char *p, int flags, ...) { (void)p; (void)flags; return 10; }
static int mock_ioctl(int fd, unsigned long op, ...) {
 (void)fd;
 if(op==FPC_TEE_IOC_LOAD) return 1;
 if(mode==2 && op==FPC_TEE_IOC_WAIT_IRQ) return 0;
 va_list ap; va_start(ap,op); struct fpc_tee_tac *t=va_arg(ap,struct fpc_tee_tac *); va_end(ap);
 if(op!=FPC_TEE_IOC_TAC) abort();
 uint32_t *w=(void *)(uintptr_t)t->buf; calls++;
 t->status=0;
 if(w[0]==10 && w[1]==0 && mode==1) t->status=-1;
 if(w[0]==11 && mode==1) abort();
 if(w[0]==11 && w[1]==7) clears++;
 if(w[0]==11 && w[1]==8) w[2]=0;
 if(w[0]==3 && w[1]==2) {w[2]=0x12345678; w[3]=0x90abcdef;}
 if(mode==2 && w[0]==11 && w[1]==2) {
  w[2]=++samples==1 ? 1 : 0;
  t->status=w[2] ? 6 : 0;
 }
 if(mode==2 && w[0]==11 && (w[1]==3 || w[1]==4)) w[2]=42;
 return 0;
}
#define open mock_open
#define ioctl mock_ioctl
#define main fptool_main
#include "../fptool.c"
#undef main
int main(int argc,char **argv) {
 if(argc!=3) return 2;
 mode=atoi(argv[1]);
 char *args[]={"fptool",argv[2],NULL};
 int rc=fptool_main(2,args);
 if(mode==1 && (rc!=1 || calls!=2)) return 3;
 if(mode==0 && rc) return 4;
 if(clears) return 5;
 if(!strcmp(argv[2],"build-info") && calls!=1) return 6;
 if(!strcmp(argv[2],"challenge") && calls!=2) return 7;
 if(mode==2 && (samples!=2 || rc)) return 8;
 fprintf(stderr,"PASS %s mode %d (%d exchanges)\n",argv[2],mode,calls);
 return 0;
}

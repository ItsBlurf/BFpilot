#include "../src/full_archive_client.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static int progress_calls,current_calls,cancel_test,admitted;
static uint64_t task_id;
static uint64_t progress_done, progress_total;
void bfpilot_log(const char *format,...){(void)format;}
static int cancelled(void *context){(void)context;return cancel_test && progress_done>0;}
static void progress(void *context,uint64_t done,uint64_t total){
 (void)context;progress_done=done;progress_total=total;progress_calls++;
}
static void current(void *context,const char *path){(void)context;if(path && *path)current_calls++;}
static int started(void *context,uint64_t id){(void)context;task_id=id;return 0;}
static void accepted(void *context){(void)context;admitted=1;}
int main(int argc,char **argv){
 signal(SIGPIPE,SIG_IGN);if(argc!=2)return 2;cancel_test=!strcmp(argv[1],"cancel");
 if(!strncmp(argv[1],"stop_",5)) {
   printf("stop=%d\n",bfpilot_full_archive_stop());
   return 0;
 }
 if(!strcmp(argv[1],"idle_leftover") || !strcmp(argv[1],"idle_busy")) {
   /* Looked at once at the start, then only after the wait (300 ms here). */
   for(int i=0;i<3;i++)bfpilot_full_archive_stop_idle();
   usleep(400000);
   for(int i=0;i<3;i++)bfpilot_full_archive_stop_idle();
   return 0;
 }
 bfpilot_full_archive_callbacks_t callbacks={.started=started,.accepted=accepted,.cancelled=cancelled,.progress=progress,.current=current};
 char error[1024]={0};int quiet=-1;
 int rc=bfpilot_full_archive_extract("/owned/input.zip","/owned/private-stage","test-password",&callbacks,error,sizeof(error),&quiet);
 printf("rc=%d quiet=%d progress=%d current=%d error=%s\n",rc,quiet,progress_calls,current_calls,error);
 printf("decoder=%llu/%llu\n",(unsigned long long)progress_done,(unsigned long long)progress_total);
 // The protocol function must return before publication can be acknowledged.
 if(admitted && quiet){int ack=bfpilot_full_archive_ack(task_id);printf("ack=%d\n",ack);if(ack)return 3;}
 if(!strcmp(argv[1],"idle_after")) {
   bfpilot_full_archive_stop_idle();printf("early\n");fflush(stdout);
   usleep(400000);
   for(int i=0;i<3;i++)bfpilot_full_archive_stop_idle();
 }
 return 0;
}

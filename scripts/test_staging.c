/* Host exercises a private test volume root; PS5 additionally exercises actual
 * /data and USB0 selection without creating an incomplete homebrew title. */
#include <stdio.h>
static FILE *report;
#define BFPILOT_STAGE_TRACE(...) do { if(report) { fprintf(report,"TRACE "); fprintf(report,__VA_ARGS__); fflush(report); } } while(0)
#include "../src/staging.c"
#include "../src/tree_chmod.h"
#ifdef BFPILOT_NATIVE_TEST
#include <ps5/payload.h>
#endif
static int sync_fault;
int __real_fsync(int);
int __wrap_fsync(int fd) { if(sync_fault){errno=EIO;return -1;}return __real_fsync(fd); }
static int failures;
static void check(const char *name,int pass) { fprintf(report,"%s %s\n",pass?"PASS":"FAIL",name);fflush(report);failures+=!pass; }
static int removed_count;
static int fail_remove(const char *path){(void)path;removed_count++;errno=EIO;return -1;}
static int deny_remove(const char *path){(void)path;removed_count++;errno=EACCES;return -1;}
static int test_remove(const char *path){char cmd[1200];snprintf(cmd,sizeof(cmd),"rm -rf '%s'",path);removed_count++;return system(cmd)==0?0:-1;}
static int test_alive(long pid){return pid==424242;}
static int put(const char *path) { int fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0400);if(fd<0)return -1;int rc=write(fd,"staged bytes",12)==12 && fsync(fd)==0 && close(fd)==0;return rc?0:-1; }
int main(void) {
 char root[256],result[300],tree[512],file[1024],stage[1024],base[1024];
#ifdef BFPILOT_NATIVE_TEST
 snprintf(root,sizeof(root),"/data/test/bfpilot-staging-controls-r5d");
#else
 snprintf(root,sizeof(root),"/tmp/bfpilot-staging-%ld",(long)getpid());
#endif
 if(mkdir(root,0700)!=0)return 2;
 snprintf(result,sizeof(result),"%s/results.txt",root);
#ifdef BFPILOT_NATIVE_TEST
 report=fopen(result,"wx");
#else
 report=stdout;
#endif
 if(!report)return 3;
 snprintf(tree,sizeof(tree),"%s/tree",root);if(mkdir(tree,0700)!=0)return 4;
 snprintf(file,sizeof(file),"%s/readonly",tree);if(put(file)!=0)return 5;
 struct stat st;lstat(tree,&st);
 int rc=stage_at(root,&st,"copy",tree,stage,sizeof(stage));
 check("private stage outside source subtree",rc==0 && !contains(tree,stage) && strstr(stage,"/.bfpilot-staging/copy-")!=NULL);
 if(rc!=0)return 6;
 char first[1024];snprintf(first,sizeof(first),"%s",stage);
 rc=stage_at(root,&st,"copy",tree,stage,sizeof(stage));
 fprintf(report,"DETAIL existing-stage rc=%d errno=%d\n",rc,errno);
 check("unique stage identity",rc==0 && strcmp(first,stage));
 struct stat foreign=st;foreign.st_dev++;
 rc=stage_at(root,&foreign,"copy",NULL,stage,sizeof(stage));
 check("foreign device refused",rc!=0 && errno==EXDEV);
 rc=stage_at(root,&st,"copy",root,stage,sizeof(stage));
 check("source containing every available stage refused",rc!=0 && errno==EINVAL);
 rc=stage_at(root,&st,"copy",NULL,stage,8);
 fprintf(report,"DETAIL short-buffer rc=%d errno=%d\n",rc,errno);
 check("small output buffer refused",rc!=0 && errno==ENAMETOOLONG);
 rc=bfpilot_stage_path(root,"../bad",stage,sizeof(stage));
 check("invalid stage kind refused",rc!=0 && errno==EINVAL);
 snprintf(base,sizeof(base),"%s/.bfpilot-staging",root);
#ifndef BFPILOT_NATIVE_TEST
 char held[1024];snprintf(held,sizeof(held),"%s/held-stage",root);
 rename(base,held);symlink(tree,base);
 rc=stage_at(root,&st,"copy",NULL,stage,sizeof(stage));
 check("symlink staging directory never followed",rc!=0 && (errno==ELOOP || errno==ENOTDIR));
 unlink(base);rename(held,base);
#endif
 rc=bfpilot_tree_finalize(tree,0777,NULL,NULL);lstat(file,&st);
 check("checked final sync and permissions",rc==0 && (st.st_mode&0777)==0777);
 sync_fault=1;rc=bfpilot_tree_finalize(tree,0777,NULL,NULL);sync_fault=0;
 check("finalization propagates fsync EIO",rc==-EIO);
#ifdef BFPILOT_NATIVE_TEST
 const char *parents[]={"/data/homebrew","/mnt/usb0"};
 for(int i=0;i<2;i++) {
  struct stat parent;
  if(stat(parents[i],&parent)!=0)return 7;
  rc=bfpilot_stage_path(parents[i],"extract",stage,sizeof(stage));
  fprintf(report,"DETAIL native parent=%s rc=%d errno=%d\n",parents[i],rc,errno);
  char name[128];snprintf(name,sizeof(name),"native same-device isolated stage %s",parents[i]);
  int fd=rc==0?open(stage,O_WRONLY|O_CREAT|O_EXCL,0600):-1;
  struct stat output={0};if(fd>=0){fstat(fd,&output);close(fd);}
  check(name,rc==0 && fd>=0 && output.st_dev==parent.st_dev && !contains("/data/homebrew",stage) && !contains("/mnt/usb0/homebrew",stage));
  if(fd>=0)unlink(stage);
  fprintf(report,"LOCATION %s => %s\n",parents[i],stage);
 }
#endif
 {
  check("stage owner parses exact name",bfpilot_stage_owner("copy-120-67164-573230223-20","copy")==120);
  check("stage owner rejects truncated pid",bfpilot_stage_owner("copy-4294967297-1-2-3","copy")<0);
  check("stage owner rejects other kind and suffix",bfpilot_stage_owner("upload-120-1-2-3","copy")<0 && bfpilot_stage_owner("copy-120-1-2-3x","copy")<0 && bfpilot_stage_owner("copy-120-1-2","copy")<0 && bfpilot_stage_owner("copy-0-1-2-3","copy")<0);
  long began=bfpilot_stage_seconds();
  char sweep[512],p1[700],p2[700],p3[700],p4[700],p5[700],p6[700],link[700];
  snprintf(sweep,sizeof(sweep),"%s/sweep",root);mkdir(sweep,0700);
  snprintf(p1,sizeof(p1),"%s/copy-99991-1-2-3",sweep);mkdir(p1,0700);
  snprintf(p2,sizeof(p2),"%s/copy-99991-1-2-3/inner",sweep);mkdir(p2,0700);
  snprintf(p3,sizeof(p3),"%s/copy-424242-1-2-3",sweep);mkdir(p3,0700);
  snprintf(p4,sizeof(p4),"%s/upload-99991-1-2-3",sweep);put(p4);
  snprintf(p5,sizeof(p5),"%s/copy-%ld-%ld-2-3",sweep,(long)getpid(),began);mkdir(p5,0700);
  snprintf(p6,sizeof(p6),"%s/copy-99992-1-2-4",sweep);put(p6);
  snprintf(link,sizeof(link),"%s/copy-99993-1-2-5",sweep);symlink(tree,link);
  check("sweep aborts on first fatal removal",bfpilot_stage_sweep_base(sweep,"copy",fail_remove,test_alive,began)==-EIO && removed_count==1);
  removed_count=0;
  check("sweep goes on after a protected entry",bfpilot_stage_sweep_base(sweep,"copy",deny_remove,test_alive,began)==-EACCES && removed_count==2);
  removed_count=0;
  /* From before a restart: the number of a running process, and our own. */
  char f1[700],f2[700],own[700];
  snprintf(f1,sizeof(f1),"%s/copy-424242-%ld-2-6",sweep,began+100000);mkdir(f1,0700);
  snprintf(f2,sizeof(f2),"%s/copy-%ld-%ld-2-7",sweep,(long)getpid(),began+100000);mkdir(f2,0700);
  snprintf(own,sizeof(own),"%s/copy-%ld-%ld-2-8",sweep,(long)getpid(),began-1);mkdir(own,0700);
  int n=bfpilot_stage_sweep_base(sweep,"copy",test_remove,test_alive,began);
  struct stat ls;
  check("sweep removes copy stages of exited processes and earlier starts",n==5 && removed_count==5 && lstat(f1,&ls)!=0 && lstat(f2,&ls)!=0 && lstat(own,&ls)!=0 && lstat(p1,&ls)!=0 && lstat(p6,&ls)!=0);
  check("sweep keeps live, own, other kind and links",lstat(p3,&ls)==0 && lstat(p4,&ls)==0 && lstat(p5,&ls)==0 && lstat(link,&ls)==0 && lstat(file,&ls)==0);
  check("sweep of missing base is empty",bfpilot_stage_sweep_base("/nonexistent-bfpilot-stage","copy",test_remove,test_alive,began)==0);
  unlink(link);rmdir(p3);unlink(p4);rmdir(p5);
#ifndef BFPILOT_NATIVE_TEST
  for(int i=0;i<4097;i++) {
    snprintf(p1,sizeof(p1),"%s/other-%d",sweep,i);
    int fd=open(p1,O_CREAT|O_EXCL|O_WRONLY,0600);
    if(fd<0)return 2;
    close(fd);
  }
  check("rejected entries count towards sweep limit",bfpilot_stage_sweep_base(sweep,"copy",test_remove,test_alive,began)==-E2BIG);
  for(int i=0;i<4097;i++) {snprintf(p1,sizeof(p1),"%s/other-%d",sweep,i);unlink(p1);}
#endif
  rmdir(sweep);
 }
 unlink(file);rmdir(tree);rmdir(base);
 fprintf(report,"SUMMARY failures=%d\n",failures);
#ifdef BFPILOT_NATIVE_TEST
 fclose(report);payload_exit(failures!=0);
#else
 rmdir(root);
#endif
 return failures!=0;
}

"""Run the production settings commit body against real temporary host files."""
import argparse
from pathlib import Path
import subprocess
import tempfile
ROOT=Path(__file__).resolve().parents[1]


def main():
    p=argparse.ArgumentParser()
    p.add_argument('--compiler',default='g++')
    p.add_argument('--compiler-arg',action='append',default=[])
    p.add_argument('--out',required=True,type=Path)
    args=p.parse_args()
    body=(ROOT/'src/SettingsCommit.h').read_text()
    body=body[body.index('namespace SettingsStorage'):]
    # Replace only OS operations to inject failures; retain transaction branches.
    for old,new in [('std::fwrite','test_write'),('std::fflush','test_flush'),
                    ('fsync(fileno(output))','test_sync(output)'),('std::fclose','test_close'),
                    ('std::remove','test_remove'),('std::rename','test_rename')]:
        body=body.replace(old,new)
    harness=r'''
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <string>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif
static bool shortWrite=false, corruptWrite=false, failFlush=false, failSync=false, failRemove=false;
static int closeCall=0, failCloseAt=0, renameCall=0, failRenameAt=0;
static bool failRestore=false;
size_t test_write(const void* ptr,size_t size,size_t count,FILE* f){
  if(shortWrite)return std::fwrite(ptr,size,count-1,f);
  if(corruptWrite){std::string bad(static_cast<const char*>(ptr),count);bad[0]='X';return std::fwrite(bad.data(),size,count,f);}
  return std::fwrite(ptr,size,count,f);
}
int test_flush(FILE* f){int rc=std::fflush(f);return failFlush?EOF:rc;}
int test_sync(FILE* f){
#ifdef _WIN32
  int rc=_commit(_fileno(f));
#else
  int rc=fsync(fileno(f));
#endif
  return failSync?-1:rc;
}
int test_close(FILE* f){int rc=std::fclose(f);return ++closeCall==failCloseAt?EOF:rc;}
int test_remove(const char* p){if(failRemove){errno=EACCES;return -1;}return std::remove(p);}
int test_rename(const char* a,const char* b){++renameCall;if(renameCall==failRenameAt||(failRestore&&renameCall==3)){errno=EACCES;return -1;}return std::rename(a,b);}
void writeFile(const std::string& p,const std::string& s){FILE* f=std::fopen(p.c_str(),"wb");assert(f);assert(std::fwrite(s.data(),1,s.size(),f)==s.size());assert(!std::fclose(f));}
std::string readFile(const std::string& p){FILE* f=std::fopen(p.c_str(),"rb");if(!f)return {};std::string s;for(int c;(c=std::fgetc(f))!=EOF;)s+=char(c);assert(!std::fclose(f));return s;}
'''
    tests=r'''
int main(int argc,char** argv){
  assert(argc==2);
  std::string root=argv[1],live=root+"/settings.json",tmp=live+".role.tmp",bak=live+".role.bak";
  const std::string old="{\"m\":1,\"keep\":\"Home\"}\n",next="{\"m\":3,\"keep\":\"Home\"}\n";
  for(int fault=0;fault<11;++fault){
    shortWrite=corruptWrite=failFlush=failSync=failRemove=failRestore=false;
    closeCall=failCloseAt=renameCall=failRenameAt=0;
    writeFile(live,old);writeFile(bak,"earlier valid backup");
    if(fault==1)shortWrite=true;
    if(fault==2)corruptWrite=true;
    if(fault==3)failFlush=true;
    if(fault==4)failSync=true;
    if(fault==5)failCloseAt=2;
    if(fault==6)failRemove=true;
    if(fault==7)failRenameAt=1;
    if(fault==8)failRenameAt=2;
    if(fault==9){failRenameAt=2;failRestore=true;}
    if(fault==10)failCloseAt=3;
    bool ok=SettingsStorage::commitRoleSettings(live.c_str(),tmp.c_str(),bak.c_str(),next.data(),next.size());
    assert(ok==(fault==0));
    if(fault==0){assert(readFile(live)==next);assert(readFile(bak)==old);}
    else if(fault==9){assert(readFile(live).empty());assert(readFile(bak)==old);}
    else assert(readFile(live)==old);
  }
  assert(!SettingsStorage::commitRoleSettings(live.c_str(),tmp.c_str(),bak.c_str(),nullptr,0));
  assert(!SettingsStorage::commitRoleSettings((root+"/missing").c_str(),tmp.c_str(),bak.c_str(),next.data(),next.size()));
}
'''
    out=args.out.resolve();out.mkdir(parents=True,exist_ok=True)
    cpp=out/'settings_commit_runtime.cpp';exe=out/'settings_commit_runtime.exe'
    cpp.write_text(harness+body+tests)
    subprocess.run([args.compiler,*args.compiler_arg,'-std=c++17','-Wall','-Wextra','-Werror',str(cpp),'-o',str(exe)],check=True)
    with tempfile.TemporaryDirectory(prefix='settings-commit-',dir=out) as directory:
        subprocess.run([str(exe),directory],check=True)
    print('PASS settings commit: exact bytes, short/corrupt writes, flush/sync/close failures, rename and rollback recovery')


if __name__=='__main__':main()

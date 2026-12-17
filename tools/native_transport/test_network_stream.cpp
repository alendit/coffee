#include "network_stream.h"
#include "network_test_platform.h"
#include <sys/socket.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <cstdio>

void run(bool truncated, bool abandon, size_t prefix_bytes) {
 fprintf(stderr,"case truncated=%d abandon=%d prefix=%zu\n",truncated,abandon,prefix_bytes);
 int sockets[2];assert(socketpair(AF_UNIX,SOCK_STREAM,0,sockets)==0);
 fcntl(sockets[1],F_SETFL,O_NONBLOCK);
 std::atomic<bool> stop_sender(false);
 std::vector<uint8_t> body(1024*1024);
 for(size_t n=0;n<body.size();++n)body[n]=static_cast<uint8_t>(n*17+3);
 size_t send_bytes=truncated?120000:body.size();
 assert(coffee_network_stream_start(sockets[0],body.data(),prefix_bytes,body.size()));
 assert(!coffee_network_stream_start(sockets[0],nullptr,0,1));
 std::thread sender([&]{
  size_t offset=prefix_bytes;
  while(offset<send_bytes && !stop_sender.load()){
   size_t wanted=std::min<size_t>(1703,send_bytes-offset);
   ssize_t n=send(sockets[1],body.data()+offset,wanted,0);
   if(n<0 && (errno==EAGAIN || errno==EWOULDBLOCK)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));continue;
   }
   if(n<=0)break;
   offset+=n;
  }
  shutdown(sockets[1],SHUT_WR);
 });
 std::vector<uint8_t> actual;
 const uint8_t *bytes;size_t count;
 while(coffee_network_stream_next(&bytes,&count)){
  assert(count<=COFFEE_NETWORK_BLOCK_BYTES);
  const uint8_t *another = nullptr;
  size_t size = 0;
  assert(!coffee_network_stream_next(&another,&size));
  actual.insert(actual.end(),bytes,bytes+count);
  if(abandon)break;
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
  coffee_network_stream_release();
 }
 const char *error=coffee_network_stream_finish();
 fprintf(stderr,"joined bytes=%zu\n",actual.size());
 stop_sender.store(true);
 shutdown(sockets[0],SHUT_RDWR);
 if(abandon)shutdown(sockets[1],SHUT_RDWR);
 sender.join();close(sockets[0]);close(sockets[1]);
 assert(allocations==0);
 if(!truncated && !abandon){assert(error==nullptr);assert(actual==body);}
 if(truncated)assert(error!=nullptr);
 if(abandon)assert(actual.size()==COFFEE_NETWORK_BLOCK_BYTES);
}
int main(){
 signal(SIGPIPE,SIG_IGN);
 assert(!coffee_network_stream_start(1,nullptr,1,1));
 assert(!coffee_network_stream_start(1,nullptr,0,0));
 assert(!coffee_network_stream_start(FD_SETSIZE,nullptr,0,1));
 run(false,false,COFFEE_NETWORK_BLOCK_BYTES);
 run(false,false,237);run(true,false,0);run(false,true,512);
 for(int n=0;n<10;++n)run(false,false,n);
 puts("PASS native TCP pipeline, fragmentation, early EOF, sink abandonment and reuse");
}

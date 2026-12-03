#define RIBBIT_PAIRED_HOST 1
#include "../src/controllers/paired_upload.cpp"
#include <csignal>
#include <fstream>
#include <iostream>
#include <thread>

namespace {
void check(bool ok,const char *name){
  if(!ok){std::cerr<<"FAIL "<<name<<"\n";std::exit(1);}
  std::cout<<"PASS "<<name<<"\n";
}
std::string fileBytes(const std::string &p){std::ifstream input(p,std::ios::binary);return {std::istreambuf_iterator<char>(input),{}};}
struct Response{
  int status=0;std::string body;
  bool value(const std::string &field,const std::string &expected)const{return body.find("\""+field+"\":\""+expected+"\"")!=body.npos;}
};
Response request(const std::string &method,const std::string &path,const std::string &headers={},const std::string &data={},
                 bool loseReply=false,const char *host="192.168.5.3",long overrideLength=-1){
  int pair[2];if(socketpair(AF_UNIX,SOCK_STREAM,0,pair))std::abort();
  std::thread reader([&]{dispatch(pair[1]);close(pair[1]);});
  auto wire=method+" "+path+" HTTP/1.1\r\nHost: "+host+"\r\n"+headers;
  if(method=="POST")wire+="Content-Length: "+std::to_string(overrideLength<0?data.size():size_t(overrideLength))+"\r\n";
  wire+="\r\n";writeAll(pair[0],wire);if(!data.empty())writeAll(pair[0],data);
  shutdown(pair[0],SHUT_WR);
  std::string replyBytes;
  if(!loseReply){char part[2048];ssize_t n;while((n=recv(pair[0],part,sizeof(part),0))>0)replyBytes.append(part,n);}
  close(pair[0]);reader.join();
  Response result;
  auto split=replyBytes.find("\r\n\r\n");
  if(split!=replyBytes.npos){sscanf(replyBytes.c_str(),"HTTP/1.1 %d",&result.status);result.body=replyBytes.substr(split+4);}
  return result;
}
}
int main(int argc,char **argv){
  if(argc!=2)return 2;
  std::signal(SIGPIPE,SIG_IGN);
  PairedFixture::root=std::string(argv[1])+"/paired-fixture";
  std::filesystem::create_directories(Catalog::storage().books);
  localHost="192.168.5.3";localOrigin="http://"+localHost;sessionVolume=PairedFixture::card;
  const std::string origin="Origin: "+localOrigin+"\r\n",token(32,'1'), id(32,'a'),second(32,'b'),third(32,'c');
  const auto auth=origin+"Authorization: Bearer "+token+"\r\n";
  auto upload=[&](const std::string &i){return auth+"X-Request-ID: "+i+"\r\nContent-Type: application/epub+zip\r\n";};
  gate.open("015432",token,now());
  check(request("GET","/").status==200 && request("GET","/status").status==403,"only pairing page is available before authorization");
  check(request("GET","/books/rr-a.epub").status==404&&request("POST","/upload/rr-a.epub",origin).status==404,"legacy file and mutation paths have no handler");
  check(request("POST","/pair","Origin: http://other.invalid\r\n","015432").status==403&&
        request("POST","/pair",origin,"015432",false,"other.invalid").status==403,"pairing requires the selected interface Host and origin");
  check(request("POST","/pair",origin,"000000").status==403&&request("GET","/status").status==403,"wrong challenge cannot inspect intake status");
  check(request("POST","/pair",origin,"015432").value("token",token)&&request("POST","/pair",origin,"015432").status==409,"actual pairing exchanges one reader challenge for one authorized client");
  check(request("GET","/status",auth).body.find("\"available\":")!=std::string::npos,"authorized selection reads card capacity");
  check(request("POST","/intake",upload(id),"",false,"192.168.5.3",UploadSession::FILE_LIMIT+1).status==413,"intake rejects declared 25 MiB plus one before staging");
  check(request("POST","/intake",upload(id),"not an EPUB").status==422&&std::filesystem::is_empty(Catalog::storage().books),"invalid EPUB never enters Library");
  auto bytes=fileBytes("src/embed/rr-a.epub"),wanted=Opds::digestText(bytes);
  request("POST","/intake",upload(id),bytes,true);
  auto recovered=request("GET","/status",auth+"X-Request-ID: "+id+"\r\n");
  check(recovered.status==200&&recovered.value("state","added")&&recovered.value("digest",wanted),"lost POST response is recovered from verified on-card content and index");
  std::string saved,sum;Opds::findPublication(Catalog::storage(),source,id,saved,sum);
  check(Opds::provenance(PairedFixture::root,saved,wanted)==Opds::Provenance::Browser,"browser origin requires exact primary filename and bytes");
  auto dup=request("POST","/intake",upload(second),bytes);
  check(dup.value("state","duplicate")&&dup.value("digest",wanted)&&booksDir.files.size()==1,"same validated bytes produce an independent duplicate receipt and one local copy");
  PairedFixture::failIndex=true;
  auto other=fileBytes("src/embed/rr-b.epub");auto pending=request("POST","/intake",upload(third),other);
  check(pending.value("state","index-pending")&&pending.value("digest",Opds::digestText(other)),"published EPUB reports pending if indexing fails");
  PairedFixture::failIndex=false;
  check(request("GET","/status",auth+"X-Request-ID: "+third+"\r\n").value("state","added")&&booksDir.files.size()==2,"status retries only the index and verifies its durable receipt");
  check(request("POST","/end",auth).value("state","ended")&&!gate.alive(now()),"explicit End revokes the active browser session");
  gate.open("123456",std::string(32,'2'),now());
  check(request("GET","/status",auth).status==403,"old bearer cannot inspect the next reader session");
}

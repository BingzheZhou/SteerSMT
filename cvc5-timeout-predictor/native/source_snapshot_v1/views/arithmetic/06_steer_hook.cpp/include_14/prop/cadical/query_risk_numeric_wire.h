// Immutable experimental numeric transport. All decode storage is automatic;
// this path never invokes JSON, std::string/vector, malloc, or ordinary new.
#ifndef STEERSMT_QUERY_RISK_NUMERIC_WIRE_H
#define STEERSMT_QUERY_RISK_NUMERIC_WIRE_H
#include "prop/cadical/query_risk_model.h"
#include <cerrno>
#include <climits>
#include <limits>
namespace steersmt::nativerisk::numericwire {
constexpr size_t HeaderBytes=512,RowBytes=712,Rows=28,PacketBytes=20448;
constexpr const char* ContractSha="7d17f313efa7bf8d5bb1cfb0630d953cf3ba028523e31876cfe2e8c15c5b15fd";
static_assert(sizeof(double)==8&&std::numeric_limits<double>::is_iec559,"wire needs IEEE754 binary64");
// No provenance/calibration enum is accepted from the packet.
struct Binding {
 uint64_t query_start_ns=0;
 const char *actual_profile=nullptr,*actual_source=nullptr,*origin_profile=nullptr;
 const char *model=nullptr,*receipt=nullptr,*dataset=nullptr,*validation=nullptr,*packet=nullptr;
};
enum class Error:uint8_t {None,Binding,Fd,Access,Seals,Stat,Size,Read,Changed,Hash,Header,RowsHash,RowIdentity,Numeric};
inline const char* errorName(Error e) noexcept {
 switch(e){case Error::None:return "none";case Error::Binding:return "binding";case Error::Fd:return "fd";case Error::Access:return "access";case Error::Seals:return "seals";case Error::Stat:return "stat";case Error::Size:return "size";case Error::Read:return "read";case Error::Changed:return "changed";case Error::Hash:return "hash";case Error::Header:return "header";case Error::RowsHash:return "rows_hash";case Error::RowIdentity:return "row_identity";case Error::Numeric:return "numeric";}return "unknown";
}
class StackSha256 {
 uint32_t h_[8]={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
 uint8_t block_[64]{};size_t used_=0;uint64_t count_=0;
 static uint32_t rr(uint32_t x,unsigned n) noexcept{return (x>>n)|(x<<(32-n));}
 void compress(const uint8_t* b) noexcept {
  static constexpr uint32_t k[64]={0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
  uint32_t w[64]{};for(size_t i=0;i<16;++i)for(size_t j=0;j<4;++j)w[i]=(w[i]<<8)|b[i*4+j];
  for(size_t i=16;i<64;++i){uint32_t a=w[i-15],z=w[i-2];w[i]=w[i-16]+(rr(a,7)^rr(a,18)^(a>>3))+w[i-7]+(rr(z,17)^rr(z,19)^(z>>10));}
  uint32_t a=h_[0],b0=h_[1],c=h_[2],d=h_[3],e=h_[4],f=h_[5],g=h_[6],h=h_[7];
  for(size_t i=0;i<64;++i){uint32_t t=h+(rr(e,6)^rr(e,11)^rr(e,25))+((e&f)^(~e&g))+k[i]+w[i];uint32_t u=(rr(a,2)^rr(a,13)^rr(a,22))+((a&b0)^(a&c)^(b0&c));h=g;g=f;f=e;e=d+t;d=c;c=b0;b0=a;a=t+u;}
  h_[0]+=a;h_[1]+=b0;h_[2]+=c;h_[3]+=d;h_[4]+=e;h_[5]+=f;h_[6]+=g;h_[7]+=h;
 }
 public:
 void update(const uint8_t* p,size_t n) noexcept {count_+=n;while(n){size_t take=64-used_;if(take>n)take=n;std::memcpy(block_+used_,p,take);used_+=take;p+=take;n-=take;if(used_==64){compress(block_);used_=0;}}}
 void finish(uint8_t out[32]) noexcept {
  const uint64_t bits=count_*8;block_[used_++]=0x80;
  if(used_>56){while(used_<64)block_[used_++]=0;compress(block_);used_=0;}
  while(used_<56)block_[used_++]=0;for(size_t i=0;i<8;++i)block_[56+i]=uint8_t(bits>>(56-i*8));compress(block_);
  for(size_t i=0;i<8;++i)for(size_t j=0;j<4;++j)out[i*4+j]=uint8_t(h_[i]>>(24-j*8));
 }
};
inline void digest(const uint8_t* p,size_t n,uint8_t out[32]) noexcept {StackSha256 s;s.update(p,n);s.finish(out);}
inline unsigned hex(char c) noexcept {return c>='0'&&c<='9'?unsigned(c-'0'):unsigned(c-'a'+10);}
inline bool isHash(const char* s) noexcept {if(!s)return false;for(size_t i=0;i<64;++i)if(!((s[i]>='0'&&s[i]<='9')||(s[i]>='a'&&s[i]<='f')))return false;return s[64]==0;}
inline bool matchesHash(const uint8_t* raw,const char* s) noexcept {if(!isHash(s))return false;unsigned difference=0;for(size_t i=0;i<32;++i)difference|=raw[i]^((hex(s[2*i])<<4)|hex(s[2*i+1]));return difference==0;}
inline uint32_t u32(const uint8_t* p) noexcept {uint32_t x=0;for(unsigned i=0;i<4;++i)x|=uint32_t(p[i])<<(i*8);return x;}
inline uint64_t u64(const uint8_t* p) noexcept {uint64_t x=0;for(unsigned i=0;i<8;++i)x|=uint64_t(p[i])<<(i*8);return x;}
inline double real(const uint8_t* p) noexcept {uint64_t bits=u64(p);double x;std::memcpy(&x,&bits,8);return x;}
inline bool zero(const uint8_t* p,size_t n) noexcept {unsigned v=0;for(size_t i=0;i<n;++i)v|=p[i];return !v;}
inline bool validBinding(const Binding& b) noexcept {
 const char* hashes[]={b.actual_profile,b.actual_source,b.origin_profile,b.model,b.receipt,b.dataset,b.validation,b.packet};
 if(!b.query_start_ns)return false;for(const char* h:hashes)if(!isHash(h))return false;return true;
}
// Fixed memory decode. out remains invalid on every rejected packet. Header
// values are compared to the launcher's separately validated boundary, not
// treated as independently authoritative provenance supplied by a memfd.
inline Error decode(const uint8_t* bytes,size_t n,const Binding& b,Models& out) noexcept {
 out=Models{};if(!validBinding(b))return Error::Binding;if(n!=PacketBytes)return Error::Size;
 uint8_t hash[32]{};digest(bytes,n,hash);if(!matchesHash(hash,b.packet))return Error::Hash;
 if(std::memcmp(bytes,"C5NRBIN1",8)||u32(bytes+8)!=1||u32(bytes+12)!=HeaderBytes||u32(bytes+16)!=PacketBytes||u32(bytes+20)!=RowBytes||u32(bytes+24)!=Rows||u32(bytes+28)!=queryrisk::FeatureSchema||u32(bytes+32)!=queryrisk::FeatureCount||u32(bytes+36)!=4||u32(bytes+40)!=Landmarks.size()||u32(bytes+44)!=1||u64(bytes+48)!=b.query_start_ns||u64(bytes+56)!=600*queryrisk::Second||u64(bytes+64)!=2*queryrisk::Second||u32(bytes+100)||!zero(bytes+424,88))return Error::Header;
 for(size_t i=0;i<Landmarks.size();++i)if(u32(bytes+72+i*4)!=Landmarks[i])return Error::Header;
 const char* expected[]={b.actual_profile,b.actual_source,b.origin_profile,b.model,b.receipt,b.dataset,b.validation,CoreSha,ContractSha};
 for(size_t i=0;i<9;++i)if(!matchesHash(bytes+104+32*i,expected[i]))return Error::Header;
 digest(bytes+HeaderBytes,n-HeaderBytes,hash);if(std::memcmp(hash,bytes+392,32))return Error::RowsHash;
 Models candidate;
 for(size_t row=0;row<Rows;++row){const size_t logic=row/Landmarks.size(),bin=row%Landmarks.size();const uint8_t* p=bytes+HeaderBytes+row*RowBytes;
  if(u32(p)!=logic+1||u32(p+4)!=Landmarks[bin])return Error::RowIdentity;
  const uint32_t vm=u32(p+36),mm=u32(p+40);
  if(u32(p+24)!=queryrisk::FeatureSchema||u32(p+28)!=0||u32(p+44)||(vm>>queryrisk::FeatureCount)||(mm>>queryrisk::FeatureCount))return Error::Numeric;
  auto& t=candidate.rows[logic][bin];auto& c=t.core;t.actual_elapsed_ns_min=u64(p+8);t.actual_elapsed_ns_max=u64(p+16);c.minimum_fresh_workers=u32(p+32);
  std::array<double,queryrisk::FeatureCount>* arrays[]={&c.log_mean,&c.log_std,&c.value_weight,&c.mask_mean,&c.mask_std,&c.mask_weight};
  size_t offset=48;for(auto* a:arrays)for(double& x:*a){x=real(p+offset);offset+=8;}
  c.intercept=real(p+offset);offset+=8;c.threshold=real(p+offset);offset+=8;t.elapsed_log_mean=real(p+offset);offset+=8;t.elapsed_log_std=real(p+offset);offset+=8;t.elapsed_weight=real(p+offset);
  for(size_t i=0;i<queryrisk::FeatureCount;++i){c.value_active[i]=bool(vm&(uint32_t(1)<<i));c.mask_active[i]=bool(mm&(uint32_t(1)<<i));}
  if(!validTimed(t,bin))return Error::Numeric;
 }
 // This pre-existing enum is the unchanged evaluator's numeric-admission bit:
 // origin M/R and parameters were validated by the trusted parent and sealed
 // transport checks above. It DOES NOT assert calibration/deployability on the
 // actual artifact/profile; all experimental telemetry stays UNVALIDATED.
 for(auto& logic:candidate.rows)for(auto& t:logic)t.core.calibration=queryrisk::Calibration::ValidatedExternalArtifact;
 candidate.valid=true;out=candidate;return Error::None;
}
constexpr int GetSeals=1034,SealSeal=1,SealShrink=2,SealGrow=4,SealWrite=8,RequiredSeals=15;
inline bool sameStat(const struct stat& a,const struct stat& b) noexcept {
 return a.st_dev==b.st_dev&&a.st_ino==b.st_ino&&a.st_size==b.st_size&&a.st_mode==b.st_mode&&a.st_uid==b.st_uid&&a.st_mtim.tv_sec==b.st_mtim.tv_sec&&a.st_mtim.tv_nsec==b.st_mtim.tv_nsec&&a.st_ctim.tv_sec==b.st_ctim.tv_sec&&a.st_ctim.tv_nsec==b.st_ctim.tv_nsec;
}
// Borrowed read-only fd: do not change offset, close, unlock, or mutate it.
inline Error load(int fd,const Binding& b,Models& out) noexcept {
 out=Models{};if(!validBinding(b))return Error::Binding;if(fd<3)return Error::Fd;
 const int flags=fcntl(fd,F_GETFL);if(flags<0)return Error::Fd;if((flags&O_ACCMODE)!=O_RDONLY)return Error::Access;
 const int seals=fcntl(fd,GetSeals);if(seals<0||(seals&RequiredSeals)!=RequiredSeals)return Error::Seals;
 struct stat before{},after{};if(fstat(fd,&before)||!S_ISREG(before.st_mode)||before.st_uid!=geteuid())return Error::Stat;
 if(before.st_size!=off_t(PacketBytes))return Error::Size;
 std::array<uint8_t,PacketBytes> bytes{};size_t done=0;
 while(done<bytes.size()){ssize_t got=pread(fd,bytes.data()+done,bytes.size()-done,off_t(done));if(got<0&&errno==EINTR)continue;if(got<=0)return Error::Read;done+=size_t(got);}
 if(fstat(fd,&after)||!sameStat(before,after)||fcntl(fd,GetSeals)!=seals)return Error::Changed;
 return decode(bytes.data(),bytes.size(),b,out);
}
inline int decimalFd(const char* s) noexcept {
 if(!s||!*s)return -1;unsigned value=0;for(size_t i=0;s[i];++i){if(i>=10||s[i]<'0'||s[i]>'9')return -1;unsigned d=unsigned(s[i]-'0');if(value>(unsigned(INT_MAX)-d)/10)return -1;value=value*10+d;}return value>=3?int(value):-1;
}
} // namespace steersmt::nativerisk::numericwire
#endif

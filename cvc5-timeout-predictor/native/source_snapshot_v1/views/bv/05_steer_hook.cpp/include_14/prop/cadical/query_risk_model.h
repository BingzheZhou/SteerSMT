// Opt-in bounded artifact loader. No files or heap are touched in default OFF.
#ifndef STEERSMT_QUERY_RISK_MODEL_H
#define STEERSMT_QUERY_RISK_MODEL_H
#include "prop/cadical/query_risk_core_v2.h"
#include "vendor/json.hpp"
#include <string>
#include <vector>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
namespace steersmt::nativerisk {
inline constexpr const char* CoreSha="72fc222cfff35cc2e54359c36bc9f2514990302e2c8cbc467fd633d4ab41f2d3";
inline constexpr const char* PublisherContract="native_publishers_shared_history_latest_due_v3";
inline constexpr const char* Target="same_invocation_whole_formula_off600_timeout";
inline constexpr std::array<unsigned,7> Landmarks{15,30,60,120,200,300,450};
inline constexpr const char* TimeContract="latest_due_bin_actual_elapsed_log1p_7landmarks_v3";
inline bool scheduleMatches(const nlohmann::json& x) noexcept {
 try {const auto& a=x.at("landmarks_s");if(!a.is_array()||a.size()!=Landmarks.size())return false;
  for(size_t i=0;i<Landmarks.size();++i)if(!a[i].is_number_unsigned()||a[i].get<uint64_t>()!=Landmarks[i])return false;
  return true;
 }catch(...){return false;}
}
// Integer selection: actual==boundary belongs to the new bin. The last bin
// stays open after 200s; real global/effective 90s admission remains separate.
inline int latestDueBin(uint64_t actualElapsedNs) noexcept {
 int found=-1;for(size_t i=0;i<Landmarks.size();++i){if(actualElapsedNs<uint64_t(Landmarks[i])*queryrisk::Second)break;found=int(i);}return found;
}
struct TimedParameters {
 queryrisk::Parameters core;
 uint64_t actual_elapsed_ns_min=0,actual_elapsed_ns_max=0;
 double elapsed_log_mean=0,elapsed_log_std=0,elapsed_weight=0;
};
inline bool validTimed(const TimedParameters& p,size_t bin) noexcept {
 if(bin>=Landmarks.size()||!queryrisk::valid(p.core)
    ||p.actual_elapsed_ns_min>p.actual_elapsed_ns_max
    ||p.actual_elapsed_ns_min<uint64_t(Landmarks[bin])*queryrisk::Second
    ||p.actual_elapsed_ns_max>600*queryrisk::Second
    ||(bin+1<Landmarks.size()&&p.actual_elapsed_ns_max>=uint64_t(Landmarks[bin+1])*queryrisk::Second)
    ||!std::isfinite(p.elapsed_log_mean)||!std::isfinite(p.elapsed_log_std)
    ||p.elapsed_log_std<=0||!std::isfinite(p.elapsed_weight))return false;
 return true;
}
inline bool coversActualTime(const TimedParameters& p,size_t bin,uint64_t actualElapsedNs) noexcept {
 return validTimed(p,bin)&&latestDueBin(actualElapsedNs)==int(bin)
     &&actualElapsedNs>=p.actual_elapsed_ns_min&&actualElapsedNs<=p.actual_elapsed_ns_max;
}
// Preserve the exact 13-feature core. A calibrated external time term adjusts
// only its intercept, using this actual callback's elapsed time, never nominal.
inline std::optional<queryrisk::Parameters> adjustForActualTime(
    const TimedParameters& p,size_t bin,uint64_t actualElapsedNs) noexcept {
 if(!coversActualTime(p,bin,actualElapsedNs))return std::nullopt;
 auto adjusted=p.core;
 const double elapsedSeconds=double(actualElapsedNs)/double(queryrisk::Second);
 const long double timeTerm=(static_cast<long double>(std::log1p(elapsedSeconds))-p.elapsed_log_mean)
     /p.elapsed_log_std*p.elapsed_weight;
 if(!std::isfinite(timeTerm))return std::nullopt;
 adjusted.intercept+=static_cast<double>(timeTerm);
 if(!queryrisk::valid(adjusted))return std::nullopt;
 return adjusted;
}
inline queryrisk::Decision evaluateTimed(const queryrisk::Aggregate& a,
    const TimedParameters& p,size_t bin,uint64_t actualElapsedNs,
    const queryrisk::Admission& admission) noexcept {
 const auto adjusted=adjustForActualTime(p,bin,actualElapsedNs);
 return adjusted?queryrisk::evaluate(a,*adjusted,admission):queryrisk::Decision{};
}
// Standard SHA-256, private to this small loader; no new link dependency.
inline std::string sha256(const std::string& text) {
 static constexpr uint32_t k[64]={0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
 auto rr=[](uint32_t v,unsigned n){return (v>>n)|(v<<(32-n));};
 std::vector<uint8_t> b(text.begin(),text.end());const uint64_t bits=uint64_t(b.size())*8;b.push_back(0x80);while(b.size()%64!=56)b.push_back(0);for(int i=7;i>=0;--i)b.push_back(uint8_t(bits>>(i*8)));
 uint32_t h[8]={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
 for(size_t off=0;off<b.size();off+=64){uint32_t w[64]{};for(unsigned i=0;i<16;++i)for(unsigned j=0;j<4;++j)w[i]=(w[i]<<8)|b[off+4*i+j];for(unsigned i=16;i<64;++i){const auto a=w[i-15],z=w[i-2];w[i]=w[i-16]+(rr(a,7)^rr(a,18)^(a>>3))+w[i-7]+(rr(z,17)^rr(z,19)^(z>>10));}uint32_t a=h[0],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],v=h[1],z=h[7];for(unsigned i=0;i<64;++i){uint32_t t=z+(rr(e,6)^rr(e,11)^rr(e,25))+((e&f)^(~e&g))+k[i]+w[i];uint32_t u=(rr(a,2)^rr(a,13)^rr(a,22))+((a&v)^(a&c)^(v&c));z=g;g=f;f=e;e=d+t;d=c;c=v;v=a;a=t+u;}h[0]+=a;h[1]+=v;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=z;}
 const char* hex="0123456789abcdef";std::string out;out.reserve(64);for(auto v:h)for(int i=7;i>=0;--i)out.push_back(hex[(v>>(i*4))&15]);return out;
}
inline bool isSha(const char* x) noexcept {if(!x||std::strlen(x)!=64)return false;for(size_t i=0;i<64;++i)if(!((x[i]>='0'&&x[i]<='9')||(x[i]>='a'&&x[i]<='f')))return false;return true;}
inline bool readPinned(const char* path,const char* digest,std::string& output) {
 if(!path||!*path||!isSha(digest))return false;
 int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);if(fd<0)return false;
 struct stat a{},b{};bool ok=fstat(fd,&a)==0&&S_ISREG(a.st_mode)&&!(a.st_mode&0222)&&a.st_size>0&&a.st_size<=262144;
 if(ok){output.resize(size_t(a.st_size));size_t n=0;while(n<output.size()){ssize_t got=read(fd,output.data()+n,output.size()-n);if(got<=0){ok=false;break;}n+=size_t(got);}ok=ok&&fstat(fd,&b)==0&&a.st_dev==b.st_dev&&a.st_ino==b.st_ino&&a.st_size==b.st_size&&a.st_mtim.tv_sec==b.st_mtim.tv_sec&&a.st_mtim.tv_nsec==b.st_mtim.tv_nsec&&a.st_ctim.tv_sec==b.st_ctim.tv_sec&&a.st_ctim.tv_nsec==b.st_ctim.tv_nsec;}
 close(fd);return ok&&sha256(output)==digest;
}
struct Models {bool valid=false;std::array<std::array<TimedParameters,Landmarks.size()>,4> rows{};};
inline int logicId(const char* text) noexcept {if(!text)return 0;const char* names[]={"QF_LIA","QF_LRA","QF_NIA","QF_BV"};for(int i=0;i<4;++i)if(!std::strcmp(text,names[i]))return i+1;return 0;}
// Shape/numeric parsing never grants calibration. This helper also lets
// protocol tests reject a wrong row grid without forging an approved receipt.
inline bool parseUnvalidatedRows(const nlohmann::json& m,Models& out) noexcept {
 out=Models{};try {
 std::array<std::array<bool,Landmarks.size()>,4> seen{};if(!m.at("models").is_array()||m.at("models").size()!=4*Landmarks.size())return false;
 for(const auto& row:m.at("models")){int logic=logicId(row.at("input_logic").get<std::string>().c_str())-1;int lm=-1;for(size_t i=0;i<Landmarks.size();++i)if(row.at("landmark_s").is_number_unsigned()&&row.at("landmark_s").get<uint64_t>()==Landmarks[i])lm=int(i);if(logic<0||lm<0||seen[logic][lm])return false;seen[logic][lm]=true;auto& timed=out.rows[logic][lm];auto& p=timed.core;auto v=row.at("parameters");
 auto time=row.at("actual_elapsed");
 // JSON must carry integer nanoseconds, not lossy floating-point boundaries.
 if(!time.at("minimum_ns").is_number_unsigned()||!time.at("maximum_ns").is_number_unsigned())return false;
 timed.actual_elapsed_ns_min=time.at("minimum_ns").get<uint64_t>();timed.actual_elapsed_ns_max=time.at("maximum_ns").get<uint64_t>();
 timed.elapsed_log_mean=time.at("log_mean").get<double>();timed.elapsed_log_std=time.at("log_std").get<double>();timed.elapsed_weight=time.at("weight").get<double>();
 p.log_mean=v.at("log_mean").get<decltype(p.log_mean)>();p.log_std=v.at("log_std").get<decltype(p.log_std)>();p.value_weight=v.at("value_weight").get<decltype(p.value_weight)>();p.mask_mean=v.at("mask_mean").get<decltype(p.mask_mean)>();p.mask_std=v.at("mask_std").get<decltype(p.mask_std)>();p.mask_weight=v.at("mask_weight").get<decltype(p.mask_weight)>();p.value_active=v.at("value_active").get<decltype(p.value_active)>();p.mask_active=v.at("mask_active").get<decltype(p.mask_active)>();p.intercept=v.at("intercept").get<double>();p.threshold=v.at("threshold").get<double>();p.minimum_fresh_workers=v.at("minimum_fresh_workers").get<size_t>();if(!validTimed(timed,size_t(lm)))return false;
 }
 return true;
 }catch(...){out=Models{};return false;}
}
inline Models loadModel(const char* profile,const char* modelPath,const char* modelSha,const char* receiptPath,const char* receiptSha) noexcept {
 Models out;try {
 if(!isSha(profile)||!isSha(modelSha)||!isSha(receiptSha))return out;
 std::string modelText,receiptText;if(!readPinned(modelPath,modelSha,modelText)||!readPinned(receiptPath,receiptSha,receiptText))return out;
 auto m=nlohmann::json::parse(modelText),r=nlohmann::json::parse(receiptText);
 auto binding=[&](const nlohmann::json& x){return x.at("host_profile_sha256")==profile&&x.at("publisher_contract")==PublisherContract&&x.at("core_sha256")==CoreSha&&x.at("feature_schema")==queryrisk::FeatureSchema&&x.at("target")==Target&&x.at("population_contract")=="partial_with_population_masks"&&x.at("freshness_ns")==uint64_t(2*queryrisk::Second)&&scheduleMatches(x)&&x.at("capture_time_contract")==TimeContract&&x.at("actual_time_covariate")=="log1p_seconds_standardized";};
 if(m.at("schema")!="native_query_risk_model_v3"||r.at("schema")!="native_query_risk_calibration_v3"||!binding(m)||!binding(r)||r.at("model_sha256")!=modelSha||r.at("release_status")!="approved_same_host_off600"||r.at("nondeployable")!=false||!isSha(r.at("off600_dataset_sha256").get<std::string>().c_str())||!isSha(r.at("validation_receipt_sha256").get<std::string>().c_str()))return out;
 if(!parseUnvalidatedRows(m,out))return out;
 for(auto& logic:out.rows)for(auto& row:logic)
  row.core.calibration=queryrisk::Calibration::ValidatedExternalArtifact;
 out.valid=true;
 }catch(...){out.valid=false;}return out;
}
} // namespace steersmt::nativerisk
#endif

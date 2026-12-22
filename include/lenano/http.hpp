#pragma once
#include <string>
namespace lenano {
struct Response { int status=0; std::string body,type="application/json"; };
Response route(const std::string& method,const std::string& path,const std::string& body,const std::string& key,bool api_ok,bool ready);
}

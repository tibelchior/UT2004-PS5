// PS5: no HTTP client. Every transfer ends at once without a reply, callers treat that as "offline".
#include "HttpTransfer.h"
struct FHttpTransfer::FImpl {};
FHttpTransfer::FHttpTransfer( const FHttpRequest& InRequest ) : Request( InRequest ), Impl( nullptr )
{
	Done = true; Error = "HTTP is not available on this platform";
}
FHttpTransfer::~FHttpTransfer() {}
bool FHttpTransfer::Poll() { return true; }
void FHttpTransfer::Wait( int ) {}
bool FHttpTransfer::Run() { return true; }
size_t FHttpTransfer::Write( char*, size_t, size_t, void* ) { return 0; }
const std::string* SystemCaBundle() { return nullptr; }

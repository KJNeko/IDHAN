#include "WorkerProcess.hpp"

namespace idhan::modules
{

void WorkerProcess::retire( const std::string& reason )
{
	if ( !alive() || m_retiring.exchange( true ) ) return;

	Json::Value request {};
	request[ ipc::field::TYPE ] = ipc::toWire( ipc::MessageType::SHUTDOWN );
	if ( post( request ) )
	{
		// The IO thread stays live to flush SHUTDOWN, receive final replies and reap
		// the child on EOF. terminate() notifies this condition on every exit.
		std::unique_lock guard { m_manifest_mutex };
		if ( m_manifest_ready.wait_for( guard, std::chrono::seconds { 2 }, [ this ] { return !alive(); } ) ) return;
	}

	terminate( reason, Termination::EXPECTED );
}

} // namespace idhan::modules

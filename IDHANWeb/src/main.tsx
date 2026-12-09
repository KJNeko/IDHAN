import {StrictMode} from 'react';
import {createRoot} from 'react-dom/client';
import {IDHANClient} from "@idhan/client";

const root = document.getElementById('root');
if (!root) throw new Error('#root missing from index.html');


let testing_key = "ca978112ca1bbdcafac231b39a23dc4da786eff8147c4e72b9807785afee48bb";
const host = import.meta.env.IDHAN_DEV_TARGET ?? 'http://127.0.0.1:16609';

let client = new IDHANClient({host, api_key: testing_key});

const version = await client.version();
const auth = await client.event_stream.ready;

createRoot(root).render(
	<StrictMode>
		Host: {host}
		<br/>
		Version: {JSON.stringify(version)}
		<br/>
		Session: {auth.authed ? auth.session_id : 'invalid auth'}
		<br/>
	</StrictMode>,
);

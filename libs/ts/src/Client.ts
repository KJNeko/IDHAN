import {DownloadSessions} from './DownloadSessions.js';
import {IDHANEventStream} from './EventStream.js';
import {Logger} from './Logger.js';
import {IDHANLibrary} from './Library.js';
import {Subscriptions} from './Subscriptions.js';
import type {ClientOptions} from './types.js';
import {WorkerStats} from './WorkerStats.js';

export class IDHANClient extends IDHANLibrary {
	public event_stream: IDHANEventStream;
	public log: Logger;
	public subscriptions: Subscriptions;
	public sessions: DownloadSessions;
	public workers: WorkerStats;

	constructor(options: ClientOptions) {
		super(options);
		this.event_stream = new IDHANEventStream(this);
		this.log = new Logger(this);
		this.subscriptions = new Subscriptions(this);
		this.sessions = new DownloadSessions(this);
		this.workers = new WorkerStats(this);
	}

	public close() {
		this.event_stream.close();
	}
}

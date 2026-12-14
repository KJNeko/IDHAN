import type {IDHANClient} from './Client.js';
import {EventStore} from './EventStore.js';
import type {StateEvent, WorkerStatsEvent} from './events.js';

const worker_events = ["worker_stats"] as const;

export class WorkerStats extends EventStore<"worker_stats"> {
	public stats?: WorkerStatsEvent;

	constructor(client: IDHANClient) {
		super(client, worker_events);
	}

	public isWatching(): boolean {
		return this.watching(worker_events, undefined, "workers");
	}

	public async watch(watch: boolean) {
		await this.setWatching(worker_events, undefined, "workers", watch);
	}

	protected clear() {
		this.stats = undefined;
	}

	protected apply(event: StateEvent) {
		if (event.type === "worker_stats")
			this.stats = event;
	}
}

import {StreamInterrupted} from './EventStream.js';
import type {IDHANClient} from './Client.js';
import type {StateEvent, StateEventName} from './events.js';

const notify_delay_ms = 16;

export type ScopeKey = "session_id" | "group_id";

interface Target<Name> {
	event: Name;
	id?: number;
	holders: Set<string>;
}

function targetKey(event: string, id?: number): string {
	return `${event}:${id ?? "*"}`;
}

export abstract class EventStore<Name extends StateEventName> {
	public version = 0;
	protected readonly client: IDHANClient;
	private readonly handled: ReadonlySet<string>;
	private readonly scope_key?: ScopeKey;
	private readonly targets = new Map<string, Target<Name>>();
	private listeners = new Set<() => void>();
	private notify_timer?: ReturnType<typeof setTimeout>;

	protected constructor(client: IDHANClient, handled: readonly Name[], scope_key?: ScopeKey) {
		this.client = client;
		this.handled = new Set(handled);
		this.scope_key = scope_key;

		const events = client.event_stream.events;
		for (const name of handled)
			events.on(name, event => this.receive(event as StateEvent));

		events.on("snapshot", snapshot => {
			const handled = snapshot.events.filter(event => this.handled.has(event.type));
			for (const event of handled)
				this.apply(event);
			if (handled.length > 0)
				this.changed();
		});
		events.on("auth", auth => {
			if (auth.authed && !auth.resumed)
				this.restore();
		});
		events.on("resync", () => this.restore());
	}

	/** Holders let overlapping helpers share an event: it stays subscribed until its last holder releases it. */
	public async subscribe(events: readonly Name[], id: number | undefined, holder: string) {
		const added: Name[] = [];
		for (const event of events) {
			const key = targetKey(event, id);
			const target = this.targets.get(key) ?? {event, id, holders: new Set<string>()};
			this.targets.set(key, target);
			if (target.holders.size === 0)
				added.push(event);
			target.holders.add(holder);
		}

		if (added.length === 0)
			return;

		try {
			if (this.client.event_stream.deferWatch()) return;
			await this.client.event_stream.sendExpectResponse(this.request("subscribe", added, id));
			this.subscribed(added, id);
		} catch (error) {
			if (error instanceof StreamInterrupted) return;
			this.release(added, id, holder);
			this.changed();
			throw error;
		}
	}

	public isSubscribed(event: Name, id: number | undefined, holder: string): boolean {
		return this.targets.get(targetKey(event, id))?.holders.has(holder) ?? false;
	}

	public async unsubscribe(events: readonly Name[], id: number | undefined, holder: string) {
		const released = this.release(events, id, holder);
		this.released(released, id);
		this.changed();

		if (released.length > 0 && !this.client.event_stream.deferWatch())
			await this.client.event_stream.sendExpectResponse(this.request("unsubscribe", released, id))
			.catch(error => {
				if (!(error instanceof StreamInterrupted)) throw error;
			});
	}

	protected hasTarget(event: Name, id?: number): boolean {
		return this.targets.has(targetKey(event, id));
	}

	public onChange(listener: () => void): () => void {
		this.listeners.add(listener);
		return () => {
			this.listeners.delete(listener);
		};
	}

	protected watching(events: readonly Name[], id: number | undefined, holder: string): boolean {
		return events.every(event => this.isSubscribed(event, id, holder));
	}

	protected async setWatching(events: readonly Name[], id: number | undefined, holder: string, watch: boolean) {
		if (watch)
			await this.subscribe(events, id, holder);
		else
			await this.unsubscribe(events, id, holder);
	}

	protected abstract apply(event: StateEvent): void;

	protected abstract clear(): void;

	/** Establish HTTP baselines once delta-only watches have been acknowledged. */
	protected subscribed(_events: readonly Name[], _id?: number) {
	}

	protected released(_events: readonly Name[], _id?: number) {
	}

	protected forget(id: number) {
		for (const [key, target] of this.targets)
			if (target.id === id)
				this.targets.delete(key);
	}

	protected changed() {
		if (this.notify_timer !== undefined)
			return;

		this.notify_timer = setTimeout(() => {
			this.notify_timer = undefined;
			++this.version;
			for (const listener of this.listeners)
				listener();
		}, notify_delay_ms);
	}

	private release(events: readonly Name[], id: number | undefined, holder: string): Name[] {
		const released: Name[] = [];
		for (const event of events) {
			const key = targetKey(event, id);
			const target = this.targets.get(key);
			if (target === undefined || !target.holders.delete(holder) || target.holders.size > 0)
				continue;

			this.targets.delete(key);
			released.push(event);
		}
		return released;
	}

	private receive(event: StateEvent) {
		this.apply(event);
		this.changed();
	}

	private request(type: "subscribe" | "unsubscribe", events: readonly Name[], id?: number): object {
		if (id === undefined || this.scope_key === undefined)
			return {type, events};

		return {type, events, [this.scope_key]: id};
	}

	private restore() {
		this.clear();
		this.changed();

		const by_scope = new Map<number | undefined, Name[]>();
		for (const {event, id} of this.targets.values()) {
			const events = by_scope.get(id) ?? [];
			events.push(event);
			by_scope.set(id, events);
		}

		for (const [id, events] of by_scope)
			this.client.event_stream.sendExpectResponse(this.request("subscribe", events, id))
			.then(() => this.subscribed(events, id))
			.catch(error => {
				if (!(error instanceof StreamInterrupted)) console.error("Could not resubscribe", events, id, error);
			});
	}
}

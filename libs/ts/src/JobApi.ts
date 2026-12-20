import {Http, jsonBody, query} from './Http.js';
import type {JobID, RecordID} from './ids.js';
import {checkRecordID} from './internal/integers.js';

export interface JobStatus {
	job_id: JobID;
	job_name: string;
	continuous: boolean;
	location: string;
	start_time?: number;
	end_time?: number;
	completed: boolean;
	status: 'running' | 'completed' | 'failed';
	error?: string;
	progress?: unknown;
	response?: unknown;
}

const jobIds = {keys: ['job_id']};

export class JobApi {
	constructor(private readonly http: Http) {
	}

	public async list(signal?: AbortSignal): Promise<JobStatus[]> {
		const {jobs} = await this.http.json<{ jobs: JobStatus[] }>('/jobs/status', {signal}, jobIds);
		return jobs;
	}

	/** The server returns the snapshot before removing finished jobs on its next cleanup pass. */
	public async clearFinished(): Promise<void> {
		await this.http.json('/jobs/status?cleanup=true', {cache: 'no-store'});
	}

	private async queue(path: string, options: RequestInit = {method: 'POST'}): Promise<JobID> {
		const {job_id} = await this.http.json<{ job_id: JobID }>(path, options, jobIds);
		return job_id;
	}

	public generateThumbnails(size?: number): Promise<JobID> {
		return this.queue('/jobs/thumbnails/generate' + query({size}));
	}

	public rescanMetadata(records: readonly RecordID[] | 'all'): Promise<JobID> {
		if (records !== 'all') {
			if (!records.length) throw new RangeError('Enter at least one record ID');
			records.forEach(checkRecordID);
		}
		return this.queue('/jobs/metadata/rescan', jsonBody({records: records === 'all' ? [] : records}));
	}

	/** Run ordinary VACUUM (ANALYZE) on the configured IDHAN schema. */
	public vacuumDatabase(): Promise<JobID> {
		return this.queue('/jobs/database/vacuum');
	}

	public deduplicateUrls(): Promise<JobID> {
		return this.queue('/jobs/urls/deduplicate');
	}
}

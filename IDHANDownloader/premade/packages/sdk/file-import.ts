import type {FileRequest, FileStream, ImportableFile, ImportWritable} from "./session.js";

type WritableFile = ImportableFile & { readonly writable: ImportWritable };

declare const idhan: {
	createFile(): Promise<WritableFile>;
	createFile(body: Blob): Promise<ImportableFile>;
};

export function createFile(): Promise<WritableFile>;
export function createFile(body: Blob): Promise<ImportableFile>;
export function createFile(body?: Blob): Promise<ImportableFile> {
	return body === undefined ? idhan.createFile() : idhan.createFile(body);
}

export async function downloadFile(
	request: FileRequest, fetchStream: (request: FileRequest) => Promise<FileStream>
): Promise<ImportableFile> {
	const file = await createFile();
	const writer = file.writable;
	try {
		const stream = await fetchStream(request);
		await stream.pipeTo(writer);
		return file;
	} catch (error) {
		await writer.abort().catch(() => undefined);
		throw error;
	}
}

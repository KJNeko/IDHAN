import {generator, parser} from "../packages/sdk/decorators.js";
import type {GeneratorInput, ParserMetadata} from "../packages/sdk/parser.js";
import type {Session} from "../packages/sdk/session.js";
import {ImageParams, LocalizedIdParams} from "./routes.js";
import {filename} from "../packages/sdk/urls.js";
import {
	type Artwork,
	PixivHttpError,
	availableOriginal,
	fetchArtistArtworkIds,
	fetchArtworkDetails,
	fetchArtworkPages,
	fetchDirectArtwork,
	fetchUgoiraFile,
} from "./api.js";

export {urlClasses} from "./routes.js";

const parserId = "pixiv";

async function lookupArtwork(id: string, source: URL, session: Session): Promise<Artwork> {
	try {
		return await fetchDirectArtwork(id, source);
	} catch (error) {
		if (error instanceof PixivHttpError && error.status === 429) throw error;
		console.log(`Direct lookup of artwork ${id} failed, trying the web API:`, error);
	}

	try {
		return await fetchArtworkDetails(id, source);
	} catch (error) {
		if (error instanceof PixivHttpError && (error.status === 404 || error.status === 410)) {
			throw session.unavailable(`Pixiv artwork ${id} no longer exists`);
		}
		throw error;
	}
}

async function artworkFiles(artwork: Artwork, source: URL): Promise<URL[]> {
	if (artwork.animated) {
		return [await fetchUgoiraFile(artwork.id, source)];
	}
	const original = artwork.pageCount === 1 ? availableOriginal(artwork.original) : undefined;
	if (original) return [original];
	return fetchArtworkPages(artwork, source);
}

@parser(
	{
		id: parserId,
		version: 1,
	}
)
export default class Pixiv {
	declare static readonly metadata: ParserMetadata;

	@generator("image", ImageParams)
	async image(
		input: GeneratorInput<ImageParams>,
		session: Session
	): Promise<void> {
		const url = new URL(`/img-original/${input.params.path}`, input.domain);
		const match = /^(\d+)/.exec(filename(url));

		if (match === null || match[1] === undefined) {
			throw new Error("Image filename has no Pixiv artwork ID");
		}

		console.log(`Image belongs to artwork ${match[1]}`);
		await session.queueFollow(new URL(`/artworks/${match[1]}`, "https://www.pixiv.net"));
	}

	@generator("user", LocalizedIdParams)
	async user(
		input: GeneratorInput<LocalizedIdParams>,
		session: Session
	): Promise<void> {
		const artistId = input.params.id;
		const source = new URL(`/users/${artistId}/illustrations`, input.domain);

		let ids: string[];
		try {
			ids = await fetchArtistArtworkIds(artistId, source);
		} catch (error) {
			if (session.subscription && error instanceof PixivHttpError && error.status === 404) {
				throw session.subscription.dead(`Pixiv artist ${artistId} profile returned HTTP 404`);
			}
			throw error;
		}

		const previous = session.subscription?.checkpoint.seenArtworkIds;
		const seen = new Set(Array.isArray(previous) ? previous : []);
		const fresh = ids.filter(id => !seen.has(id));
		console.log(`Artist ${artistId} has ${ids.length} artworks, following ${fresh.length}`);

		for (const id of fresh) {
			await session.queueFollow(new URL(`/artworks/${id}`, input.domain));
		}

		await session.subscription?.setCheckpoint({seenArtworkIds: ids});
	}

	@generator("post", LocalizedIdParams)
	async post(
		input: GeneratorInput<LocalizedIdParams>,
		session: Session
	): Promise<void> {
		const id = input.params.id;
		const source = new URL(`/artworks/${id}`, input.domain);

		const artwork = await lookupArtwork(id, source, session);
		const files = await artworkFiles(artwork, source);
		console.log(`Importing ${files.length} files from artwork ${id}`);
		await this.importArtwork(artwork, source, session, files);
	}

	private async importArtwork(
		artwork: Artwork, source: URL, session: Session, files: readonly URL[],
	): Promise<void> {
		const {author} = artwork;
		const tags = new Set(artwork.tags);
		tags.add(`creator:${author.name}`);
		tags.add(`pixiv id:${author.id}`);

		const recommendation = {generator: "user", params: {id: author.id}, label: author.name};

		const metadata = {
			postedAt: artwork.uploadedAt,
			postUrl: source,
			tags: {pixiv: Array.from(tags)},
			recommendedSubscriptions: [recommendation],
		};

		const failures: unknown[] = [];
		for (const file of files) {
			try {
				const request = {url: file, referer: source};
				await session.import(request, {...metadata, filename: filename(file)});
			} catch (error) {
				failures.push(error);
			}
		}
		if (failures.length > 0) {
			throw new AggregateError(failures, `Pixiv artwork ${artwork.id} failed to queue ${failures.length} imports. ${String(failures[0])}`);
		}
	}
}

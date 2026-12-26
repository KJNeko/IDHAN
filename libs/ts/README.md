# IDHAN TypeScript client

`@idhan/client` is an ESM package for apps that talk to the IDHAN server. It uses the runtime's built-in `fetch`.

From `libs/ts`, install the development dependency and build the JavaScript and type declarations.

```sh
npm install
npm run build
```

Install the folder into another app with `npm install /path/to/IDHAN/libs/ts`.

```ts
import {IdhanClient} from '@idhan/client';

const client = new IdhanClient({baseUrl: 'http://localhost:8080'});
const {status} = await client.health();
```

Set `baseUrl` to your server URL. Pass `apiKey` to the constructor to use it with `verifyAuthentication()`. HTTP errors
throw `IdhanApiError`, which exposes the response status.

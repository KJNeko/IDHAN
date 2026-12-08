import {registerPanel} from '../registry';
import {advancedImportPanel} from './AdvancedImportPanel';
import {clusterManagerPanel} from './ClusterManagerPanel';
import {compactGridPanel} from './CompactGridPanel';
import {databaseStatsPanel} from './DatabaseStatsPanel';
import {downloaderSecretsPanel} from './DownloaderSecretsPanel';
import {downloadsPanel} from './DownloadsPanel';
import {embeddingComparePanel} from './EmbeddingComparePanel';
import {embeddingSearchPanel} from './EmbeddingSearchPanel';
import {embeddingsPanel} from './EmbeddingsPanel';
import {fileRelationshipsPanel} from './FileRelationshipsPanel';
import {gridPanel} from './GridPanel';
import {importPanel} from './ImportPanel';
import {jobMonitorPanel} from './JobMonitorPanel';
import {logViewerPanel} from './LogViewerPanel';
import {mediaViewerPanel} from './MediaViewerPanel';
import {notesPanel} from './NotesPanel';
import {recordInfoPanel} from './RecordInfoPanel';
import {recommendedSubscriptionsPanel} from './RecommendedSubscriptionsPanel';
import {searchPanel} from './SearchPanel';
import {subscriptionsPanel} from './SubscriptionsPanel';
import {tagDomainManagerPanel} from './TagDomainManagerPanel';
import {tagEditorPanel} from './TagEditorPanel';
import {tagRelationshipsPanel} from './TagRelationshipsPanel';
import {urlListPanel} from './UrlListPanel';

let registered = false;

export function registerBuiltinPanels(): void {
	if (registered) return;
	registered = true;

	const panels = [
		searchPanel,
		gridPanel,
		compactGridPanel,
		mediaViewerPanel,
		fileRelationshipsPanel,
		recordInfoPanel,
		tagEditorPanel,
		urlListPanel,
		notesPanel,
		importPanel,
		advancedImportPanel,
		downloadsPanel,
		subscriptionsPanel,
		recommendedSubscriptionsPanel,
		jobMonitorPanel,
		logViewerPanel,
		clusterManagerPanel,
		downloaderSecretsPanel,
		databaseStatsPanel,
		tagDomainManagerPanel,
		tagRelationshipsPanel,
		embeddingsPanel,
		embeddingSearchPanel,
		embeddingComparePanel,
	];
	for (const panel of panels) registerPanel(panel);
}

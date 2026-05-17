import { BrowserRouter, Routes, Route } from 'react-router-dom';
import { RunList } from './components/RunList';
import { RunReview } from './components/RunReview';
import { PrRunList } from './components/PrRunList';

export default function App() {
  return (
    <BrowserRouter>
      <Routes>
        <Route path="/" element={<RunList />} />
        <Route path="/prs/:prKey" element={<PrRunList />} />
        <Route path="/results/:runId" element={<RunReview />} />
      </Routes>
    </BrowserRouter>
  );
}

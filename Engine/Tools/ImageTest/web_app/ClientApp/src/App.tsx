import { BrowserRouter, Routes, Route } from 'react-router-dom';
import { RunList } from './components/RunList';
import { RunReview } from './components/RunReview';

export default function App() {
  return (
    <BrowserRouter>
      <Routes>
        <Route path="/" element={<RunList />} />
        <Route path="/results/:runId" element={<RunReview />} />
      </Routes>
    </BrowserRouter>
  );
}
